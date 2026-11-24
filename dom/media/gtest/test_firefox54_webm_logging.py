#!/usr/bin/env python3
"""Run the actual WebM logging callback and MOZ_LOG forwarding macro.

Host formatting substitutes for NSPR and the log sink. The callback and
macro are extracted unchanged; this does not run a native demuxer.
"""
import argparse
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--cxx', default='c++')
    parser.add_argument('--emit-packet-probe', type=Path)
    args = parser.parse_args()
    source = (args.source or ROOT / 'dom/media/webm/WebMDemuxer.cpp').read_text()
    extract = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
    callback = extract(source, 'static void webmdemux_log(', inline=True)
    packet_calls = []
    for marker in ['WEBM_DEBUG("GetNextPacket(video):', 'WEBM_DEBUG("push sample tstamp:']:
        start = source.index(marker)
        packet_calls.append(source[start:source.index(';', start) + 1])
    packet_probe = r'''
#include <cstdint>
#include <cstddef>
#include <cinttypes>
SIZE_HEADER
extern void sink(const char*, ...) __attribute__((format(printf, 1, 2)));
#define WEBM_DEBUG(...) sink(__VA_ARGS__)
void packet_probe() {
  int64_t tstamp = INT64_C(1234567890123), next_tstamp = INT64_C(1234567899999);
  int64_t duration = INT64_C(2345678901234), defaultDuration = INT64_C(3456789012345);
  size_t length = 4294967000u; bool isKeyframe = true;
PACKET_CALLS
}
'''.replace('PACKET_CALLS', '\n'.join(packet_calls))
    size_header = (ROOT / 'mfbt/SizePrintfMacros.h').read_text()
    packet_probe = packet_probe.replace('SIZE_HEADER', size_header)
    if args.emit_packet_probe:
        args.emit_packet_probe.write_text(packet_probe)
        return
    logging = (ROOT / 'xpcom/base/Logging.h').read_text()
    start = logging.index('#define MOZ_LOG(_module,_level,_args)')
    macro = logging[start:logging.index('\n\n', start)]
    code = r'''
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cinttypes>
#include <string>
#include "nestegg.h"
using std::size_t;
enum class LogLevel { Debug };
static bool enabled = true;
static int gNesteggLog;
static std::string output;
static unsigned calls;
static void sink(const char* format, ...) __attribute__((format(printf, 1, 2)));
static void sink(const char* format, ...) {
  char buffer[512]; va_list args; va_start(args, format);
  std::vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
  output = buffer;
}
SIZE_HEADER
#define WEBM_DEBUG(...) sink(__VA_ARGS__)
static void check(bool ok, const char* message) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
namespace mozilla { namespace detail {
static void log_print(int, LogLevel, const char* format, ...) {
  char buffer[512]; va_list args; va_start(args, format);
  std::vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
  output = buffer; ++calls;
}
}}
#define PR_BEGIN_MACRO do {
#define PR_END_MACRO } while (0)
#define MOZ_LOG_EXPAND_ARGS(...) __VA_ARGS__
#define MOZ_LOG_TEST(module, level) enabled
MACRO
template<size_t N, typename... Args>
static void SprintfLiteral(char (&buffer)[N], const char* format, Args... args) {
  std::snprintf(buffer, N, format, args...);
}
static int PR_vsnprintf(char* buffer, size_t length, const char* format, va_list args) {
  return std::vsnprintf(buffer, length, format, args);
}
CALLBACK
int main() {
  // The old second formatting pass consumes %% even without varargs.
  webmdemux_log(nullptr, NESTEGG_LOG_DEBUG, "%s", "progress 100%%");
  check(output.find("progress 100%%") != std::string::npos,
        "formatted percent text reaches the sink literally");
  webmdemux_log(nullptr, NESTEGG_LOG_INFO, "%s", "%s %n %p");
  check(output.find("[Nestegg-INF] %s %n %p") != std::string::npos,
        "format directives inside message remain data");
  const unsigned levels[] = {NESTEGG_LOG_DEBUG, NESTEGG_LOG_INFO,
      NESTEGG_LOG_WARNING, NESTEGG_LOG_ERROR, NESTEGG_LOG_CRITICAL, 999};
  const char* labels[] = {"DBG", "INF", "WRN", "ERR", "CRT", "UNK"};
  for (unsigned i = 0; i < 6; ++i) {
    webmdemux_log(nullptr, levels[i], "%s:%d", "message", 42);
    check(output.find(std::string("[Nestegg-") + labels[i] + "] message:42")
          != std::string::npos, "severity and callback arguments preserved");
  }
  webmdemux_log(nullptr, NESTEGG_LOG_DEBUG, "%s", std::string(600, 'x').c_str());
  check(output.size() == 255, "callback bounds message output");
  enabled = false; unsigned before = calls;
  webmdemux_log(nullptr, NESTEGG_LOG_DEBUG, "%s", "hidden");
  check(calls == before, "disabled logging bypasses sink");
  int64_t tstamp = INT64_C(1234567890123), next_tstamp = INT64_C(1234567899999);
  int64_t duration = INT64_C(2345678901234), defaultDuration = INT64_C(3456789012345);
  size_t length = 4294967000u; bool isKeyframe = true;
PACKET_CALL_0
  check(output == "GetNextPacket(video): tstamp=1234567890123, duration=2345678901234, defaultDuration=3456789012345",
        "duration fields and timestamp retain their values");
PACKET_CALL_1
  check(output == "push sample tstamp: 1234567890123 next_tstamp: 1234567899999 length: 4294967000 kf: 1",
        "sample timestamp and size fields retain their values");
  std::puts("PASS: literal message, percent directives, severity, truncation, disabled log, packet fields");
}
'''.replace('MACRO\n', macro + '\n').replace('CALLBACK\n', callback + '\n')
    for i, call in enumerate(packet_calls):
        code = code.replace('PACKET_CALL_' + str(i), call)
    code = code.replace('SIZE_HEADER', size_header)
    with tempfile.TemporaryDirectory(prefix='bluefox54-webm-log-') as directory:
        src = Path(directory) / 'check.cpp'
        binary = Path(directory) / 'check'
        src.write_text(code)
        subprocess.run([args.cxx, '-std=c++11', '-Wall', '-Wextra', '-Werror',
                        '-I' + str(ROOT / 'media/libnestegg/include'),
                        str(src), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
