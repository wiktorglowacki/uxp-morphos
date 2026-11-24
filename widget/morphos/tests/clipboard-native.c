/* Independent native clipboard peer for clipboard-probe.xul. Private VM only. */
#include <stdio.h>
#include <string.h>
#include <devices/clipboard.h>
#include <libraries/charsets.h>
#include <libraries/clipboard.h>
#include <proto/dos.h>
#include <proto/exec.h>
#define CLIPBOARD_BASE_NAME clipBase
#include <ppcinline/clipboard.h>

unsigned long __stack = 1024 * 1024;
static struct Library *clipBase;
static unsigned checks;
static const char browser[] = "browser line one\nGr\xc3\xbc\xc3\x9f" "e \xe6\xbc\xa2\xe5\xad\x97 \xf0\x9f\x94\xb4";
static const char browser_html[] = "<b>Gr\xc3\xbc\xc3\x9f" "e \xf0\x9f\x94\xb4</b>";
static const char external[] = "external line one\n\xe6\xbc\xa2\xe5\xad\x97 \xf0\x9f\x94\xb4";
static const char external_html[] = "<i>external \xf0\x9f\x94\xb4</i>";
static const char final[] = "native clipboard survives logical empty and browser exit \xf0\x9f\x94\xb4";

static int report(const char *step, int pass)
{
  FILE *f;
  ++checks;
  printf("MORPHOS-CLIPBOARD-NATIVE %s %s\n", pass ? "PASS" : "FAIL", step);
  fflush(stdout);
  f = fopen("XFER:clipboard-native-results.jsonl", "a");
  if (f) {
    fprintf(f, "{\"kind\":\"native\",\"step\":\"%s\",\"pass\":%s,\"check\":%u}\n",
            step, pass ? "true" : "false", checks);
    fclose(f);
  }
  return pass;
}

static int state(const char *value)
{
  FILE *f = fopen("XFER:clipboard-native-state", "w");
  if (!f) return 0;
  fputs(value, f);
  return fclose(f) == 0;
}

static int wait_browser(const char *wanted)
{
  unsigned i;
  for (i = 0; i < 1200; ++i) {
    char value[80] = {0};
    FILE *f = fopen("XFER:clipboard-browser-state", "r");
    if (f) { fgets(value, sizeof(value), f); fclose(f); }
    if (!strcmp(value, wanted)) return 1;
    if (!strcmp(value, "FAIL")) return 0;
    Delay(10);
  }
  return 0;
}

static int read_text(ULONG format, const char *expected)
{
  LONG error = 0, length = -1;
  char *text;
  int pass;
  struct TagItem tags[] = {
    {CLP_Charset, MIBENUM_UTF_8}, {CLP_Format, format},
    {CLP_ReadError, (IPTR)&error}, {CLP_SizeUnterminated, (IPTR)&length}, {TAG_DONE, 0}
  };
  text = ReadClipTextA(tags);
  pass = text && !error && length == (LONG)strlen(expected) &&
         !memcmp(text, expected, (size_t)length);
  if (text) FreeClipText(text);
  return pass;
}

static int write_text(const char *text, const char *html)
{
  struct TagItem tags[] = {
    {CLP_Charset, MIBENUM_UTF_8},
    {CLP_Format, html ? CLIPTXTFMT_HTML : CLIPTXTFMT_PLAIN},
    {CLP_SecondaryData, (IPTR)html}, {TAG_DONE, 0}
  };
  return WriteClipTextA(text, tags) == 0;
}

static int empty_text(void)
{
  /* A valid FTXT with a zero-length CHRS tests empty input independently of
   * WriteClipText, whose documented contract rejects zero-length text. */
  static const unsigned char empty[] = {
    'F','O','R','M',0,0,0,12,'F','T','X','T','C','H','R','S',0,0,0,0
  };
  struct MsgPort *port = CreateMsgPort();
  struct IOClipReq *io;
  int pass = 0;
  if (!port) return 0;
  io = (struct IOClipReq *)CreateIORequest(port, sizeof(*io));
  if (io) {
    if (!OpenDevice("clipboard.device", 0, (struct IORequest *)io, 0)) {
      io->io_ClipID = 0;
      io->io_Offset = 0;
      io->io_Command = CMD_WRITE;
      io->io_Data = (STRPTR)empty;
      io->io_Length = sizeof(empty);
      pass = DoIO((struct IORequest *)io) == 0 && io->io_Actual == sizeof(empty);
      if (pass) {
        io->io_Command = CMD_UPDATE;
        pass = DoIO((struct IORequest *)io) == 0;
      }
      CloseDevice((struct IORequest *)io);
    }
    DeleteIORequest((struct IORequest *)io);
  }
  DeleteMsgPort(port);
  return pass;
}

#define CHECK(label, expr) do { if (!report(label, (expr))) { state("FAIL"); goto done; } } while (0)
int main(int argc, char **argv)
{
  int result = 1;
  clipBase = OpenLibrary("clipboard.library", 52);
  if (!clipBase) { report("library-v52", 0); return result; }
  if (argc == 2 && !strcmp(argv[1], "verify-final")) {
    result = report("clipboard-survives-browser-exit", read_text(CLIPTXTFMT_PLAIN, final)) ? 0 : 1;
    goto done;
  }
  if (argc != 2 || strcmp(argv[1], "exchange")) {
    puts("usage: clipboard-native exchange|verify-final (private test clipboard)");
    goto done;
  }
  remove("XFER:clipboard-browser-state");
  remove("XFER:clipboard-native-results.jsonl");
  CHECK("peer-ready", state("ready"));
  CHECK("browser-ready", wait_browser("browser-ready"));
  CHECK("native-reads-browser-unicode", read_text(CLIPTXTFMT_PLAIN, browser));
  CHECK("native-reads-browser-html", read_text(CLIPTXTFMT_HTML, browser_html));
  CHECK("external-overwrite", write_text(external, external_html));
  CHECK("external-published", state("external"));
  CHECK("browser-read-external", wait_browser("external-read"));
  CHECK("same-transferable-republished", read_text(CLIPTXTFMT_PLAIN, browser));
  CHECK("native-empty-ftxt", empty_text());
  CHECK("empty-published", state("empty"));
  CHECK("browser-read-empty", wait_browser("empty-read"));
  CHECK("final-external-copy", write_text(final, NULL));
  CHECK("final-published", state("final"));
  CHECK("browser-finished", wait_browser("done"));
  CHECK("logical-empty-and-failed-copy-preserve-native", read_text(CLIPTXTFMT_PLAIN, final));
  result = 0;
done:
  CloseLibrary(clipBase);
  printf("MORPHOS-CLIPBOARD-NATIVE-DONE rc=%d checks=%u\n", result, checks);
  return result;
}
