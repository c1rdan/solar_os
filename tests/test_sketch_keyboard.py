"""Sketch can be drawn with from the keyboard, at every display size."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from host_cc import host_sanitizer_flags
from test_foreground_presenter import production_functions

ROOT = Path(__file__).resolve().parents[1]
SKETCH = (ROOT / "src/apps/solar_os_sketch.c").read_text()


class SketchKeyboardTest(unittest.TestCase):
    def test_arrows_and_space_draw(self):
        layout = re.search(r"typedef struct \{\n    int screen_width;.*?} sketch_layout_t;", SKETCH, re.S).group()
        held = re.search(r"#define SKETCH_HELD_KEY_MS.*", SKETCH).group()
        source = r"""#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include "solar_os_keys.h"
#include "solar_os_sketch_canvas.h"
#define SOLAR_OS_INPUT_POINTER_PRESS 1
#define SOLAR_OS_INPUT_POINTER_MOVE 2
#define SOLAR_OS_INPUT_POINTER_RELEASE 3
typedef struct {int action;} solar_os_input_pointer_event_t;
static struct {solar_os_sketch_canvas_t canvas;int pointer_x,pointer_y,tool;
    int stroke_x,stroke_y,preview_x,preview_y;
    bool drawing,dirty,render_pending,pointer_relative;
    uint8_t color,pattern,weight,move_key,move_repeats;
    uint32_t tick_ms,move_ms;} sketch;
#define SKETCH_TOOL_FILL 4
static bool sketch_is_shape_tool(void) {return false;}
static bool sketch_is_brush_tool(void) {return true;}
static uint8_t sketch_brush_color(void) {return sketch.color;}
static uint8_t sketch_brush_pattern(void) {return 0;}
static void sketch_bucket_fill(int x,int y) {(void)x;(void)y;assert(false);}
static void sketch_draw_shape(solar_os_sketch_canvas_t *c,int x,int y) {(void)c;(void)x;(void)y;assert(false);}
"""
        source += held + "\n" + layout + production_functions(
            SKETCH, ("sketch_canvas_viewport", "sketch_canvas_pointer", "sketch_arrow_step", "sketch_draw_key"))
        source += r"""
static const sketch_layout_t full={.screen_width=320,.screen_height=320,
    .canvas_x=64,.canvas_y=36,.canvas_width=256,.canvas_height=256};
static void key(uint8_t k,uint32_t after_ms) {sketch.tick_ms+=after_ms;assert(sketch_draw_key(&full,k));}
int main(void) {
    static uint8_t pixels[(256*256+3)/4];
    sketch.canvas=(solar_os_sketch_canvas_t){pixels,256,256};
    solar_os_sketch_canvas_clear(&sketch.canvas,0);
    sketch.weight=1;sketch.color=3;sketch.tick_ms=1000;
    sketch.pointer_x=64+100;sketch.pointer_y=36+100;

    /* Moving without a stroke draws nothing. Separate presses move one pixel. */
    for(int i=0;i<10;i++) key(SOLAR_OS_KEY_RIGHT,200);
    assert(sketch.pointer_x==64+110 && !sketch.dirty && sketch.pointer_relative);

    /* Space starts a stroke, arrows draw it, Space ends it. */
    key('2',200);assert(sketch.color==1);
    key(' ',200);assert(sketch.drawing);
    for(int i=0;i<5;i++) key(SOLAR_OS_KEY_DOWN,200);
    key(' ',200);assert(!sketch.drawing);
    key(SOLAR_OS_KEY_DOWN,200);
    for(int y=100;y<=105;y++) assert(solar_os_sketch_canvas_get(&sketch.canvas,110,y)==1);
    assert(solar_os_sketch_canvas_get(&sketch.canvas,110,106)==0);

    /* A held key speeds up, leaves no gaps, and stops at the edge. */
    key(' ',200);
    const int start=sketch.pointer_x-64,row=sketch.pointer_y-36;
    for(int i=0;i<30;i++) key(SOLAR_OS_KEY_RIGHT,66);
    assert(sketch.pointer_x==64+255);
    for(int x=start;x<=255;x++) assert(solar_os_sketch_canvas_get(&sketch.canvas,x,row)==1);
    /* A new press is precise again, and so is a change of direction. */
    key(SOLAR_OS_KEY_LEFT,66);assert(sketch.pointer_x==64+254);
    key(SOLAR_OS_KEY_LEFT,200);assert(sketch.pointer_x==64+253);

    key(']',200);assert(sketch.weight==2);
    key('[',200);key('[',200);assert(sketch.weight==1);
    key('t',200);assert(sketch.pattern==1);
    assert(!sketch_draw_key(&full,'s') && !sketch_draw_key(&full,SOLAR_OS_KEY_ESCAPE));
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as directory:
            path, binary = Path(directory, "keyboard.c"), Path(directory, "keyboard")
            path.write_text(source)
            subprocess.run(["cc", *host_sanitizer_flags(), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "tests/host"), "-I", str(ROOT / "include"),
                            "-I", str(ROOT / "src"), "-I", str(ROOT / "src/apps"), "-I", str(ROOT / "src/services"),
                            str(path), str(ROOT / "src/apps/solar_os_sketch_canvas.c"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_the_cursor_does_not_need_a_pointer(self):
        self.assertIn("if (sketch.pointer_relative && sketch.modal == SKETCH_MODAL_NONE)", SKETCH)
        self.assertIn("sketch.pointer_relative = layout.compact || !has_pointer;", SKETCH)


if __name__ == "__main__":
    unittest.main()
