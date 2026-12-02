//! Terminal core for the prototype: a child process on a PTY, its screen in libghostty-vt, and a flat
//! snapshot of the visible cells for the GTK side (main.c) to draw. No GTK here.

const std = @import("std");
const c = @cImport({
    @cInclude("pty.h");
    @cInclude("sys/ioctl.h");
    @cInclude("unistd.h");
    @cInclude("stdlib.h");
    @cInclude("string.h");
    @cInclude("errno.h");
    @cInclude("ghostty/vt.h");
});

/// One visible cell. flags: 1 bold, 2 italic, 4 underline, 8 inverse, 16 strikethrough, 32 faint.
/// wide: 0 narrow, 1 wide (drawn two columns), 2 spacer tail (the right half of a wide cell).
pub const TcCell = extern struct {
    cp: u32,
    fg: [3]u8,
    bg: [3]u8,
    flags: u8,
    wide: u8,
};

pub const TcFrame = extern struct {
    cols: u16,
    rows: u16,
    cells: [*]TcCell,
    fg: [3]u8,
    bg: [3]u8,
    cursor_visible: u8,
    cursor_x: u16,
    cursor_y: u16,
};

const allocator = std.heap.c_allocator;

var term: c.GhosttyTerminal = null;
var render: c.GhosttyRenderState = null;
var row_iter: c.GhosttyRenderStateRowIterator = null;
var row_cells: c.GhosttyRenderStateRowCells = null;
var master: c_int = -1;
var cols: u16 = 0;
var rows: u16 = 0;
var cell_buf: []TcCell = &.{};
var exited = false;
// the size of one cell in pixels (set by the panel before it starts): kitty graphics needs it for image sizes
var cell_w_px: u32 = 0;
var cell_h_px: u32 = 0;
// the herdr config the child reads (HERDR_CONFIG_PATH), set by the panel; NULL: herdr's own default
var child_config: ?[*:0]const u8 = null;
// the placement iterator, made once and refilled each frame
var placement_iter: c.GhosttyKittyGraphicsPlacementIterator = null;

extern var environ: [*c][*c]u8;

// PNG decoding for kitty graphics, done by the panel (plugin.c with gdk-pixbuf): RGBA8 pixels, malloc'd.
extern fn vibe_png_decode(data: [*c]const u8, len: usize, width: *u32, height: *u32) ?[*]u8;
extern fn vibe_png_free(pixels: ?*anyopaque) void;

/// The libghostty PNG callback: the decoded pixels move into a buffer from libghostty's allocator.
fn decodePng(_: ?*anyopaque, alloc_ref: [*c]const c.GhosttyAllocator, data: [*c]const u8, data_len: usize, out: [*c]c.GhosttySysImage) callconv(.c) bool {
    var w: u32 = 0;
    var h: u32 = 0;
    const pixels = vibe_png_decode(data, data_len, &w, &h) orelse return false;
    defer vibe_png_free(pixels);
    const len = @as(usize, w) * h * 4;
    const buf = c.ghostty_alloc(alloc_ref, len);
    if (buf == null) return false;
    @memcpy(buf[0..len], pixels[0..len]);
    out.*.width = w;
    out.*.height = h;
    out.*.data = buf;
    out.*.data_len = len;
    return true;
}

/// Answers from the terminal go back to the program: cursor reports and kitty graphics replies. Colour replies
/// (OSC 10/11/4 queries, ESC ]) are dropped: programs such as Claude Code and herdr read them to pick a theme, and
/// the theme they then pick colours the text differently from what this panel showed before.
fn writePty(_: c.GhosttyTerminal, _: ?*anyopaque, data: [*c]const u8, len: usize) callconv(.c) void {
    if (len >= 2 and data[0] == 0x1b and data[1] == ']') return;
    tc_write(data, len);
}

fn fail(what: []const u8, result: c.GhosttyResult) void {
    std.debug.print("termcore: {s} failed ({d})\n", .{ what, result });
}

fn resetCellBuffer() void {
    if (cell_buf.len != 0) allocator.free(cell_buf);
    cell_buf = allocator.alloc(TcCell, @as(usize, cols) * rows) catch @panic("out of memory");
}

/// Drops every HERDR_* variable: inside a herdr pane they would make herdr refuse to start as a new instance.
fn unsetHerdrEnv() void {
    while (true) {
        var found: ?[]const u8 = null;
        var i: usize = 0;
        while (environ[i] != null) : (i += 1) {
            const entry = std.mem.span(environ[i]);
            if (std.mem.startsWith(u8, entry, "HERDR_")) {
                const eq = std.mem.indexOfScalar(u8, entry, '=') orelse entry.len;
                found = entry[0..eq];
                break;
            }
        }
        const name = found orelse return;
        var buf: [256]u8 = undefined;
        if (name.len >= buf.len) return;
        @memcpy(buf[0..name.len], name);
        buf[name.len] = 0;
        _ = c.unsetenv(&buf);
    }
}

/// Starts `argv` (NULL-terminated) on a new PTY of the given size. Returns 0 on success.
pub export fn tc_start(cols_in: u16, rows_in: u16, argv: [*c][*c]u8) c_int {
    cols = cols_in;
    rows = rows_in;
    if (c.ghostty_terminal_new(null, &term, cols, rows) != c.GHOSTTY_SUCCESS) return -1;
    // kitty graphics: a storage limit turns the protocol on; PNG needs the decoder; replies go to the program
    var limit: u64 = 64 * 1024 * 1024;
    _ = c.ghostty_terminal_set(term, c.GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &limit);
    _ = c.ghostty_sys_set(c.GHOSTTY_SYS_OPT_DECODE_PNG, @ptrCast(&decodePng));
    _ = c.ghostty_terminal_set(term, c.GHOSTTY_TERMINAL_OPT_WRITE_PTY, @ptrCast(&writePty));
    // frames the way Ghostty takes them: a file or shared memory the program names, read here, not base64 in the tty.
    // Without these the program falls back to pixels inline, which is much slower for a page.
    var medium_on: bool = true;
    _ = c.ghostty_terminal_set(term, c.GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_MEDIUM_FILE, &medium_on);
    _ = c.ghostty_terminal_set(term, c.GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_MEDIUM_SHARED_MEM, &medium_on);
    _ = c.ghostty_terminal_resize(term, cols, rows, cell_w_px, cell_h_px);
    // the default colors of Ghostty itself (its default theme), not libghostty's bare black on white
    const bg: c.GhosttyColorRgb = .{ .r = 0x28, .g = 0x2c, .b = 0x34 };
    const fg: c.GhosttyColorRgb = .{ .r = 0xff, .g = 0xff, .b = 0xff };
    _ = c.ghostty_terminal_set(term, c.GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &bg);
    _ = c.ghostty_terminal_set(term, c.GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &fg);
    _ = c.ghostty_render_state_new(null, &render);
    _ = c.ghostty_render_state_row_iterator_new(null, &row_iter);
    _ = c.ghostty_render_state_row_cells_new(null, &row_cells);
    resetCellBuffer();

    var ws: c.struct_winsize = .{ .ws_row = rows, .ws_col = cols, .ws_xpixel = 0, .ws_ypixel = 0 };
    const pid = c.forkpty(&master, null, null, &ws);
    if (pid < 0) return -1;
    if (pid == 0) {
        _ = c.setenv("TERM", "xterm-256color", 1);
        unsetHerdrEnv();
        // after the unset: it drops every HERDR_* variable, this one is the panel's own
        if (child_config) |path| _ = c.setenv("HERDR_CONFIG_PATH", path, 1);
        // the program starts in the home folder, as the herdr panel did
        if (c.getenv("HOME")) |home| _ = c.chdir(home);
        _ = c.execvp(argv[0], argv);
        c._exit(127);
    }
    return 0;
}

/// The PTY's master side: the GTK main loop watches it for output.
pub export fn tc_fd() c_int {
    return master;
}

/// Reads what the child wrote and feeds it to the terminal. Returns 1 when data came, 0 when nothing,
/// -1 when the child has gone (its PTY closed).
pub export fn tc_pump() c_int {
    var buf: [65536]u8 = undefined;
    const n = c.read(master, &buf, buf.len);
    if (n > 0) {
        c.ghostty_terminal_vt_write(term, &buf, @intCast(n));
        return 1;
    }
    if (n == 0) {
        exited = true;
        return -1;
    }
    const err = std.c._errno().*;
    if (err == c.EAGAIN or err == c.EINTR) return 0;
    exited = true;
    return -1;
}

pub export fn tc_exited() c_int {
    return if (exited) 1 else 0;
}

/// Bytes typed by the user go to the child; typing returns the view to the bottom, as terminals do.
pub export fn tc_write(data: [*c]const u8, len: usize) void {
    if (master < 0 or len == 0) return;
    var off: usize = 0;
    while (off < len) {
        const n = c.write(master, data + off, len - off);
        if (n <= 0) return;
        off += @intCast(n);
    }
}

/// Pastes text into the program the way the terminal's paste does: framed in bracketed paste markers when the program
/// asked for them (mode 2004), newlines turned into carriage returns otherwise, and the bytes that could inject
/// commands removed. The text is changed in place (the caller owns it).
pub export fn tc_paste(text: [*c]u8, len: usize) void {
    if (master < 0 or len == 0) return;
    var mode = c.GhosttyTerminalModeConfig{ .mode = c.ghostty_mode_new(2004, false), .value = false };
    _ = c.ghostty_terminal_get(term, c.GHOSTTY_TERMINAL_DATA_MODE, &mode);
    const cap = len + 16; // the markers add 12 bytes; nothing else grows
    const buf = std.heap.c_allocator.alloc(u8, cap) catch return;
    defer std.heap.c_allocator.free(buf);
    var written: usize = 0;
    if (c.ghostty_paste_encode(text, len, mode.value, buf.ptr, cap, &written) != c.GHOSTTY_SUCCESS) return;
    tc_write(buf.ptr, written);
}

/// The size of one cell in pixels. The panel sets it once, before the child starts.
pub export fn tc_set_cell_px(w: u32, h: u32) void {
    cell_w_px = w;
    cell_h_px = h;
}

/// The herdr config file the child reads. The string must stay valid for the life of the panel.
pub export fn tc_set_herdr_config(path: [*c]const u8) void {
    child_config = if (path == null) null else @ptrCast(path);
}

pub export fn tc_resize(cols_in: u16, rows_in: u16) void {
    if (cols_in == cols and rows_in == rows) return;
    cols = cols_in;
    rows = rows_in;
    _ = c.ghostty_terminal_resize(term, cols, rows, cell_w_px, cell_h_px);
    var ws: c.struct_winsize = .{
        .ws_row = rows,
        .ws_col = cols,
        .ws_xpixel = @truncate(@as(u32, cols) * cell_w_px),
        .ws_ypixel = @truncate(@as(u32, rows) * cell_h_px),
    };
    _ = c.ioctl(master, c.TIOCSWINSZ, &ws);
    resetCellBuffer();
}

/// Moves the view through the scrollback by `delta` lines (negative is up).
pub export fn tc_scroll(delta: i32) void {
    const view: c.GhosttyTerminalScrollViewport = .{
        .tag = c.GHOSTTY_SCROLL_VIEWPORT_DELTA,
        .value = .{ .delta = delta },
    };
    c.ghostty_terminal_scroll_viewport(term, view);
}

/// A mouse event for the program, encoded the way it asked for: libghostty reads the tracking mode and the coordinate
/// format (cells or pixels, SGR or X10) from the terminal, and writes nothing when the program did not ask for the mouse.
/// action: 0 press, 1 release, 2 motion. button: 0 none, 1 left, 2 right, 3 middle, 4 wheel up, 5 wheel down.
/// x, y: pixels from the panel's top-left; width, height: the panel's size in pixels.
pub export fn tc_mouse(action: c_int, button: c_int, mods: u16, any_held: c_int, x: f32, y: f32, width: u32, height: u32) void {
    if (term == null or master < 0) return;
    var enc: c.GhosttyMouseEncoder = null;
    if (c.ghostty_mouse_encoder_new(null, &enc) != c.GHOSTTY_SUCCESS) return;
    defer c.ghostty_mouse_encoder_free(enc);
    var ev: c.GhosttyMouseEvent = null;
    if (c.ghostty_mouse_event_new(null, &ev) != c.GHOSTTY_SUCCESS) {
        return;
    }
    defer c.ghostty_mouse_event_free(ev);
    c.ghostty_mouse_encoder_setopt_from_terminal(enc, term);
    var size: c.GhosttyMouseEncoderSize = std.mem.zeroes(c.GhosttyMouseEncoderSize);
    size.size = @sizeOf(c.GhosttyMouseEncoderSize);
    size.screen_width = width;
    size.screen_height = height;
    size.cell_width = cell_w_px;
    size.cell_height = cell_h_px;
    c.ghostty_mouse_encoder_setopt(enc, c.GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &size);
    var held: bool = any_held != 0;
    c.ghostty_mouse_encoder_setopt(enc, c.GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &held);
    c.ghostty_mouse_event_set_action(ev, @intCast(action));
    if (button != 0) {
        c.ghostty_mouse_event_set_button(ev, @intCast(button));
    } else {
        c.ghostty_mouse_event_clear_button(ev);
    }
    c.ghostty_mouse_event_set_mods(ev, mods);
    c.ghostty_mouse_event_set_position(ev, .{ .x = x, .y = y });
    var buf: [128]u8 = undefined;
    var len: usize = 0;
    if (c.ghostty_mouse_encoder_encode(enc, ev, &buf, buf.len, &len) == c.GHOSTTY_SUCCESS and len > 0) {
        tc_write(&buf, len);
    }
}

/// The physical key of a Linux keycode (evdev: the X or Wayland hardware keycode minus 8). Physical, not the letter:
/// libghostty then picks the bytes from the key's position and the terminal's modes, as Ghostty does.
fn keyFromEvdev(code: u32) ?c.GhosttyKey {
    return switch (code) {
        1 => c.GHOSTTY_KEY_ESCAPE,
        2 => c.GHOSTTY_KEY_DIGIT_1,
        3 => c.GHOSTTY_KEY_DIGIT_2,
        4 => c.GHOSTTY_KEY_DIGIT_3,
        5 => c.GHOSTTY_KEY_DIGIT_4,
        6 => c.GHOSTTY_KEY_DIGIT_5,
        7 => c.GHOSTTY_KEY_DIGIT_6,
        8 => c.GHOSTTY_KEY_DIGIT_7,
        9 => c.GHOSTTY_KEY_DIGIT_8,
        10 => c.GHOSTTY_KEY_DIGIT_9,
        11 => c.GHOSTTY_KEY_DIGIT_0,
        12 => c.GHOSTTY_KEY_MINUS,
        13 => c.GHOSTTY_KEY_EQUAL,
        14 => c.GHOSTTY_KEY_BACKSPACE,
        15 => c.GHOSTTY_KEY_TAB,
        16 => c.GHOSTTY_KEY_Q,
        17 => c.GHOSTTY_KEY_W,
        18 => c.GHOSTTY_KEY_E,
        19 => c.GHOSTTY_KEY_R,
        20 => c.GHOSTTY_KEY_T,
        21 => c.GHOSTTY_KEY_Y,
        22 => c.GHOSTTY_KEY_U,
        23 => c.GHOSTTY_KEY_I,
        24 => c.GHOSTTY_KEY_O,
        25 => c.GHOSTTY_KEY_P,
        26 => c.GHOSTTY_KEY_BRACKET_LEFT,
        27 => c.GHOSTTY_KEY_BRACKET_RIGHT,
        28 => c.GHOSTTY_KEY_ENTER,
        29 => c.GHOSTTY_KEY_CONTROL_LEFT,
        30 => c.GHOSTTY_KEY_A,
        31 => c.GHOSTTY_KEY_S,
        32 => c.GHOSTTY_KEY_D,
        33 => c.GHOSTTY_KEY_F,
        34 => c.GHOSTTY_KEY_G,
        35 => c.GHOSTTY_KEY_H,
        36 => c.GHOSTTY_KEY_J,
        37 => c.GHOSTTY_KEY_K,
        38 => c.GHOSTTY_KEY_L,
        39 => c.GHOSTTY_KEY_SEMICOLON,
        40 => c.GHOSTTY_KEY_QUOTE,
        41 => c.GHOSTTY_KEY_BACKQUOTE,
        42 => c.GHOSTTY_KEY_SHIFT_LEFT,
        43 => c.GHOSTTY_KEY_BACKSLASH,
        44 => c.GHOSTTY_KEY_Z,
        45 => c.GHOSTTY_KEY_X,
        46 => c.GHOSTTY_KEY_C,
        47 => c.GHOSTTY_KEY_V,
        48 => c.GHOSTTY_KEY_B,
        49 => c.GHOSTTY_KEY_N,
        50 => c.GHOSTTY_KEY_M,
        51 => c.GHOSTTY_KEY_COMMA,
        52 => c.GHOSTTY_KEY_PERIOD,
        53 => c.GHOSTTY_KEY_SLASH,
        54 => c.GHOSTTY_KEY_SHIFT_RIGHT,
        55 => c.GHOSTTY_KEY_NUMPAD_MULTIPLY,
        56 => c.GHOSTTY_KEY_ALT_LEFT,
        57 => c.GHOSTTY_KEY_SPACE,
        58 => c.GHOSTTY_KEY_CAPS_LOCK,
        59...68 => @intCast(c.GHOSTTY_KEY_F1 + @as(c_int, @intCast(code - 59))),
        69 => c.GHOSTTY_KEY_NUM_LOCK,
        70 => c.GHOSTTY_KEY_SCROLL_LOCK,
        71 => c.GHOSTTY_KEY_NUMPAD_7,
        72 => c.GHOSTTY_KEY_NUMPAD_8,
        73 => c.GHOSTTY_KEY_NUMPAD_9,
        74 => c.GHOSTTY_KEY_NUMPAD_SUBTRACT,
        75 => c.GHOSTTY_KEY_NUMPAD_4,
        76 => c.GHOSTTY_KEY_NUMPAD_5,
        77 => c.GHOSTTY_KEY_NUMPAD_6,
        78 => c.GHOSTTY_KEY_NUMPAD_ADD,
        79 => c.GHOSTTY_KEY_NUMPAD_1,
        80 => c.GHOSTTY_KEY_NUMPAD_2,
        81 => c.GHOSTTY_KEY_NUMPAD_3,
        82 => c.GHOSTTY_KEY_NUMPAD_0,
        83 => c.GHOSTTY_KEY_NUMPAD_DECIMAL,
        86 => c.GHOSTTY_KEY_INTL_BACKSLASH,
        87 => c.GHOSTTY_KEY_F11,
        88 => c.GHOSTTY_KEY_F12,
        96 => c.GHOSTTY_KEY_NUMPAD_ENTER,
        97 => c.GHOSTTY_KEY_CONTROL_RIGHT,
        98 => c.GHOSTTY_KEY_NUMPAD_DIVIDE,
        99 => c.GHOSTTY_KEY_PRINT_SCREEN,
        100 => c.GHOSTTY_KEY_ALT_RIGHT,
        102 => c.GHOSTTY_KEY_HOME,
        103 => c.GHOSTTY_KEY_ARROW_UP,
        104 => c.GHOSTTY_KEY_PAGE_UP,
        105 => c.GHOSTTY_KEY_ARROW_LEFT,
        106 => c.GHOSTTY_KEY_ARROW_RIGHT,
        107 => c.GHOSTTY_KEY_END,
        108 => c.GHOSTTY_KEY_ARROW_DOWN,
        109 => c.GHOSTTY_KEY_PAGE_DOWN,
        110 => c.GHOSTTY_KEY_INSERT,
        111 => c.GHOSTTY_KEY_DELETE,
        119 => c.GHOSTTY_KEY_PAUSE,
        125 => c.GHOSTTY_KEY_META_LEFT,
        126 => c.GHOSTTY_KEY_META_RIGHT,
        127 => c.GHOSTTY_KEY_CONTEXT_MENU,
        117 => c.GHOSTTY_KEY_NUMPAD_EQUAL,
        183...194 => @intCast(c.GHOSTTY_KEY_F13 + @as(c_int, @intCast(code - 183))),
        else => null,
    };
}

// The key encoder and its event: made once, reused for every key (the mode is read from the terminal each time).
var key_encoder: c.GhosttyKeyEncoder = null;
var key_event: c.GhosttyKeyEvent = null;

/// A key of the user, for the program. libghostty encodes it as the terminal's modes say: the legacy bytes, xterm's
/// modifyOtherKeys, or the kitty keyboard protocol (which Herdr turns on, and which is how Ctrl+1 reaches it).
/// evdev: the physical key (see keyFromEvdev); action: 0 release, 1 press, 2 repeat; mods and consumed: libghostty's
/// modifier bits (shift 1, ctrl 2, alt 4, super 8) and the ones the text already used; utf8: the text the key makes
/// (empty for none); unshifted: its codepoint without shift. Returns 1 when bytes went to the program, else 0.
pub export fn tc_key(evdev: u32, action: c_int, mods: u16, consumed: u16, utf8: [*c]const u8, utf8_len: usize, unshifted: u32) c_int {
    if (term == null or master < 0) return 0;
    const key = keyFromEvdev(evdev) orelse return 0;
    if (key_encoder == null and c.ghostty_key_encoder_new(null, &key_encoder) != c.GHOSTTY_SUCCESS) return 0;
    if (key_event == null and c.ghostty_key_event_new(null, &key_event) != c.GHOSTTY_SUCCESS) return 0;
    c.ghostty_key_encoder_setopt_from_terminal(key_encoder, term);
    c.ghostty_key_event_set_action(key_event, @intCast(action));
    c.ghostty_key_event_set_key(key_event, key);
    c.ghostty_key_event_set_mods(key_event, mods);
    c.ghostty_key_event_set_consumed_mods(key_event, consumed);
    c.ghostty_key_event_set_utf8(key_event, utf8, utf8_len);
    c.ghostty_key_event_set_unshifted_codepoint(key_event, unshifted);
    var buf: [256]u8 = undefined;
    var len: usize = 0;
    if (c.ghostty_key_encoder_encode(key_encoder, key_event, &buf, buf.len, &len) == c.GHOSTTY_SUCCESS and len > 0) {
        tc_write(&buf, len);
        return 1;
    }
    return 0;
}

/// True while the program has asked for mouse reports (then the wheel is sent to it, not to the scrollback).
pub export fn tc_mouse_tracking() c_int {
    var on: bool = false;
    _ = c.ghostty_terminal_get(term, c.GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &on);
    return if (on) 1 else 0;
}

fn rgbOf(color: c.GhosttyStyleColor, default: c.GhosttyColorRgb, palette: *const [256]c.GhosttyColorRgb) [3]u8 {
    return switch (color.tag) {
        c.GHOSTTY_STYLE_COLOR_PALETTE => blk: {
            const p = palette[color.value.palette];
            break :blk .{ p.r, p.g, p.b };
        },
        c.GHOSTTY_STYLE_COLOR_RGB => .{ color.value.rgb.r, color.value.rgb.g, color.value.rgb.b },
        else => .{ default.r, default.g, default.b },
    };
}

/// Fills `out` with the visible screen. The cell array stays valid until the next resize.
pub export fn tc_snapshot(out: *TcFrame) void {
    _ = c.ghostty_render_state_update(render, term);

    var colors: c.GhosttyRenderStateColors = std.mem.zeroes(c.GhosttyRenderStateColors);
    colors.size = @sizeOf(c.GhosttyRenderStateColors);
    _ = c.ghostty_render_state_get(render, c.GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);

    var cursor: c.GhosttyRenderStateCursor = std.mem.zeroes(c.GhosttyRenderStateCursor);
    cursor.size = @sizeOf(c.GhosttyRenderStateCursor);
    _ = c.ghostty_render_state_get(render, c.GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor);

    _ = c.ghostty_render_state_get(render, c.GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, @ptrCast(&row_iter));
    const bg_default = colors.background;
    const fg_default = colors.foreground;

    var y: usize = 0;
    while (y < rows and c.ghostty_render_state_row_iterator_next(row_iter)) : (y += 1) {
        _ = c.ghostty_render_state_row_get(row_iter, c.GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, @ptrCast(&row_cells));
        var x: usize = 0;
        while (x < cols and c.ghostty_render_state_row_cells_next(row_cells)) : (x += 1) {
            var raw: c.GhosttyCell = 0;
            _ = c.ghostty_render_state_row_cells_get(row_cells, c.GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw);
            var cp: u32 = 0;
            _ = c.ghostty_cell_get(raw, c.GHOSTTY_CELL_DATA_CODEPOINT, &cp);
            var wide: c.GhosttyCellWide = c.GHOSTTY_CELL_WIDE_NARROW;
            _ = c.ghostty_cell_get(raw, c.GHOSTTY_CELL_DATA_WIDE, &wide);

            var style: c.GhosttyStyle = std.mem.zeroes(c.GhosttyStyle);
            style.size = @sizeOf(c.GhosttyStyle);
            _ = c.ghostty_render_state_row_cells_get(row_cells, c.GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style);

            var flags: u8 = 0;
            if (style.bold) flags |= 1;
            if (style.italic) flags |= 2;
            if (style.underline != 0) flags |= 4;
            if (style.inverse) flags |= 8;
            if (style.strikethrough) flags |= 16;
            if (style.faint) flags |= 32;

            cell_buf[y * cols + x] = .{
                .cp = cp,
                .fg = rgbOf(style.fg_color, fg_default, &colors.palette),
                .bg = rgbOf(style.bg_color, bg_default, &colors.palette),
                .flags = flags,
                .wide = @intCast(wide),
            };
        }
        // rows the iterator did not reach stay as they were (only happens on a size mismatch)
    }

    out.cols = cols;
    out.rows = rows;
    out.cells = cell_buf.ptr;
    out.fg = .{ fg_default.r, fg_default.g, fg_default.b };
    out.bg = .{ bg_default.r, bg_default.g, bg_default.b };
    out.cursor_visible = if (cursor.visible and cursor.viewport_has_value) 1 else 0;
    out.cursor_x = cursor.viewport_x;
    out.cursor_y = cursor.viewport_y;
}

/// One image placed on the visible screen: where it goes (cells), its size in pixels, and the part of the image shown.
pub const KittyPlacement = extern struct {
    image_id: u32,
    col: i32,
    row: i32,
    z: i32,
    px_w: u32,
    px_h: u32,
    src_x: u32,
    src_y: u32,
    src_w: u32,
    src_h: u32,
};

/// Storage-wide kitty stamp: unchanged means no image was added, replaced or removed since the last call.
pub export fn tc_kitty_generation() u64 {
    var graphics: c.GhosttyKittyGraphics = null;
    if (c.ghostty_terminal_get(term, c.GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, @ptrCast(&graphics)) != c.GHOSTTY_SUCCESS or graphics == null) return 0;
    var gen: u64 = 0;
    _ = c.ghostty_kitty_graphics_get(graphics, c.GHOSTTY_KITTY_GRAPHICS_DATA_GENERATION, &gen);
    return gen;
}

/// Writes the placements on the visible screen into `out` (room for `cap`, in order) and returns how many there are.
/// `all` gets the count of every placement on the screen, visible or not, so a caller can tell when there are none
/// at all. Virtual placements are not drawn here.
pub export fn tc_kitty_placements(out: [*c]KittyPlacement, cap: u32, all: *u32) u32 {
    all.* = 0;
    var graphics: c.GhosttyKittyGraphics = null;
    if (c.ghostty_terminal_get(term, c.GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, @ptrCast(&graphics)) != c.GHOSTTY_SUCCESS or graphics == null) return 0;
    if (placement_iter == null and c.ghostty_kitty_graphics_placement_iterator_new(null, &placement_iter) != c.GHOSTTY_SUCCESS) return 0;
    if (c.ghostty_kitty_graphics_get(graphics, c.GHOSTTY_KITTY_GRAPHICS_DATA_PLACEMENT_ITERATOR, @ptrCast(&placement_iter)) != c.GHOSTTY_SUCCESS) return 0;

    var written: u32 = 0;
    while (c.ghostty_kitty_graphics_placement_next(placement_iter)) {
        var image_id: u32 = 0;
        var is_virtual = false;
        var z: i32 = 0;
        _ = c.ghostty_kitty_graphics_placement_get(placement_iter, c.GHOSTTY_KITTY_GRAPHICS_PLACEMENT_DATA_IMAGE_ID, &image_id);
        _ = c.ghostty_kitty_graphics_placement_get(placement_iter, c.GHOSTTY_KITTY_GRAPHICS_PLACEMENT_DATA_IS_VIRTUAL, &is_virtual);
        _ = c.ghostty_kitty_graphics_placement_get(placement_iter, c.GHOSTTY_KITTY_GRAPHICS_PLACEMENT_DATA_Z, &z);
        if (is_virtual) continue;
        all.* += 1;

        const image = c.ghostty_kitty_graphics_image(graphics, image_id);
        if (image == null) continue;
        var info: c.GhosttyKittyGraphicsPlacementRenderInfo = std.mem.zeroes(c.GhosttyKittyGraphicsPlacementRenderInfo);
        info.size = @sizeOf(c.GhosttyKittyGraphicsPlacementRenderInfo);
        if (c.ghostty_kitty_graphics_placement_render_info(placement_iter, image, term, &info) != c.GHOSTTY_SUCCESS) continue;
        if (!info.viewport_visible or written >= cap) continue;
        out[written] = .{
            .image_id = image_id,
            .col = info.viewport_col,
            .row = info.viewport_row,
            .z = z,
            .px_w = info.pixel_width,
            .px_h = info.pixel_height,
            .src_x = info.source_x,
            .src_y = info.source_y,
            .src_w = info.source_width,
            .src_h = info.source_height,
        };
        written += 1;
    }
    return written;
}

/// The stored pixels of one image. `data` is borrowed: valid until the next change to the terminal.
pub const KittyImage = extern struct {
    width: u32,
    height: u32,
    format: u32, // libghostty's format: 0 RGB, 1 RGBA, 3 gray+alpha, 4 gray (never PNG here)
    data: [*c]const u8,
    data_len: usize,
    generation: u64,
};

/// Fills `out` with image `image_id`. Returns 0 when the image is not stored.
pub export fn tc_kitty_image(image_id: u32, out: [*c]KittyImage) c_int {
    var graphics: c.GhosttyKittyGraphics = null;
    if (c.ghostty_terminal_get(term, c.GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, @ptrCast(&graphics)) != c.GHOSTTY_SUCCESS or graphics == null) return 0;
    const image = c.ghostty_kitty_graphics_image(graphics, image_id);
    if (image == null) return 0;
    const keys = [_]c.GhosttyKittyGraphicsImageData{
        c.GHOSTTY_KITTY_IMAGE_DATA_WIDTH,
        c.GHOSTTY_KITTY_IMAGE_DATA_HEIGHT,
        c.GHOSTTY_KITTY_IMAGE_DATA_FORMAT,
        c.GHOSTTY_KITTY_IMAGE_DATA_DATA_PTR,
        c.GHOSTTY_KITTY_IMAGE_DATA_DATA_LEN,
        c.GHOSTTY_KITTY_IMAGE_DATA_GENERATION,
    };
    var data: ?*anyopaque = null;
    var values = [_]?*anyopaque{ &out.*.width, &out.*.height, &out.*.format, @ptrCast(&data), &out.*.data_len, &out.*.generation };
    _ = c.ghostty_kitty_graphics_image_get_multi(image, keys.len, &keys, &values, null);
    out.*.data = @ptrCast(data);
    return 1;
}
