#!/usr/bin/env python3
"""Compile the production pack-state code against a strict GL state recorder."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'gfx/gl/ScopedGLHelpers.cpp'
text = source.read_text()
start = text.index('static bool\nHasPBOState(')
code = text[start:text.index('} /* namespace gl */', start)]
harness = r'''
#include <cassert>
#include <map>
#include "GLConsts.h"
using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
struct GLContext {
    enum { ARB_pixel_buffer_object };
    bool es, arb;
    unsigned version;
    std::map<GLenum, GLint> state;
    bool IsGLES() const { return es; }
    unsigned Version() const { return version; }
    bool IsExtensionSupported(int) const { return arb; }
    bool pbo() const { return es ? version >= 300 : version >= 210 || arb; }
    bool subimage() const { return !es || version >= 300; }
    void fGetIntegerv(GLenum key, GLint* value) {
        if (key == LOCAL_GL_PIXEL_PACK_BUFFER_BINDING) assert(pbo());
        else if (key != LOCAL_GL_PACK_ALIGNMENT) assert(subimage());
        *value = state.at(key);
    }
    void fBindBuffer(GLenum target, GLuint value) {
        assert(pbo() && target == LOCAL_GL_PIXEL_PACK_BUFFER);
        state[LOCAL_GL_PIXEL_PACK_BUFFER_BINDING] = value;
    }
    void fPixelStorei(GLenum key, GLint value) {
        if (key != LOCAL_GL_PACK_ALIGNMENT) assert(subimage());
        state[key] = value;
    }
};
template<class T> struct ScopedGLWrapper {
    GLContext* mGL;
    explicit ScopedGLWrapper(GLContext* gl) : mGL(gl) {}
};
struct ScopedPackState : ScopedGLWrapper<ScopedPackState> {
    GLint mAlignment;
    GLuint mPixelBuffer;
    GLint mRowLength, mSkipPixels, mSkipRows;
    explicit ScopedPackState(GLContext*);
    void UnwrapImpl();
};
''' + code + r'''
int main() {
    for (bool es : {false, true}) {
        for (unsigned version : {120u, 200u, 210u, 300u}) {
            for (bool arb : {false, true}) {
                GLContext gl{es, arb, version,
                    {{LOCAL_GL_PACK_ALIGNMENT, 8},
                     {LOCAL_GL_PIXEL_PACK_BUFFER_BINDING, 23},
                     {LOCAL_GL_PACK_ROW_LENGTH, 9},
                     {LOCAL_GL_PACK_SKIP_PIXELS, 2},
                     {LOCAL_GL_PACK_SKIP_ROWS, 3}}};
                const auto before = gl.state;
                ScopedPackState pack(&gl);
                assert(gl.state[LOCAL_GL_PACK_ALIGNMENT] == 4);
                assert(gl.state[LOCAL_GL_PIXEL_PACK_BUFFER_BINDING] == (gl.pbo() ? 0 : 23));
                assert(gl.state[LOCAL_GL_PACK_ROW_LENGTH] == (gl.subimage() ? 0 : 9));
                assert(gl.state[LOCAL_GL_PACK_SKIP_PIXELS] == (gl.subimage() ? 0 : 2));
                assert(gl.state[LOCAL_GL_PACK_SKIP_ROWS] == (gl.subimage() ? 0 : 3));
                pack.UnwrapImpl();
                assert(gl.state == before);
            }
        }
    }
}
'''
with tempfile.TemporaryDirectory(prefix='.pack-state-', dir=Path(__file__).parent) as work:
    work = Path(work)
    cpp = work / 'check.cpp'
    cpp.write_text(harness)
    executable = work / 'check'
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(root / 'gfx/gl'), str(cpp), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('production pack-state availability and exact restoration: 16 cases PASS')
