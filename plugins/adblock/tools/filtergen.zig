//! filtergen: turns Adblock Plus / uBlock Origin filter lists into the files the ad blocker reads.
//! A port of the Python converters it replaces (convert-filters.py and convert-cosmetic.py), with the same output.
//!
//!   zig run tools/filtergen.zig -- filters OUTDIR NAME=LIST.txt[,LIST2.txt...] [NAME2=...]
//!       OUTDIR/NAME-N.json (WebKit content-rule JSON, at most 50,000 rules each) and OUTDIR/lists.txt naming them
//!   zig run tools/filtergen.zig -- cosmetic OUTDIR LIST.txt [LIST.txt ...]
//!       OUTDIR/cosmetic-generic.css and OUTDIR/cosmetic-domains.tsv (element hiding)
//!
//! Network filters: plain patterns, ||domain and |start/end anchors, * and ^, @@ exceptions, the options
//! third-party / ~third-party, the resource types script, image, stylesheet, font, media, xmlhttprequest and
//! subdocument, and domain=a.com|~b.com. Everything else (cosmetic, regex, redirect=, csp=, popup, ...) is skipped.
//! Element hiding: one CSS rule per plain selector; extended uBO syntax and exception rules are skipped.

const std = @import("std");
const Allocator = std.mem.Allocator;
const ArrayList = std.ArrayList;

/// WebKit accepts about 50,000 rules per compiled list.
const rules_per_list = 50000;
const max_list_bytes: usize = 256 * 1024 * 1024;

pub fn main(init: std.process.Init) !void {
    const a = init.arena.allocator();
    const io = init.io;

    var args: ArrayList([]const u8) = .empty;
    var it = try init.minimal.args.iterateAllocator(a);
    defer it.deinit();
    _ = it.skip();
    while (it.next()) |arg| try args.append(a, arg);

    if (args.items.len < 2) return usage();
    const mode = args.items[0];
    const outdir = args.items[1];
    const rest = args.items[2..];
    if (std.mem.eql(u8, mode, "filters")) {
        try runFilters(a, io, outdir, rest);
    } else if (std.mem.eql(u8, mode, "cosmetic")) {
        try runCosmetic(a, io, outdir, rest);
    } else {
        return usage();
    }
}

fn usage() !void {
    std.debug.print(
        \\usage: filtergen filters OUTDIR NAME=LIST.txt[,LIST2.txt...] [NAME2=...]
        \\       filtergen cosmetic OUTDIR LIST.txt [LIST.txt ...]
        \\
    , .{});
    return error.Usage;
}

// ---- helpers ----

fn readList(a: Allocator, io: std.Io, path: []const u8) ![]const u8 {
    return std.Io.Dir.cwd().readFileAlloc(io, path, a, .limited(max_list_bytes)) catch |err| {
        std.debug.print("filtergen: cannot read {s}: {s}\n", .{ path, @errorName(err) });
        return err;
    };
}

/// The lines of a list. Like Python's text mode, "\n", "\r\n" and a lone "\r" all end a line.
fn lines(data: []const u8) std.mem.SplitIterator(u8, .any) {
    return std.mem.splitAny(u8, data, "\r\n");
}

fn trim(s: []const u8) []const u8 {
    return std.mem.trim(u8, s, " \t\r\n\x0b\x0c");
}

fn writeFileAt(io: std.Io, path: []const u8, data: []const u8) !void {
    try std.Io.Dir.cwd().writeFile(io, .{ .sub_path = path, .data = data });
}

/// Appends s as a JSON string, escaped as Python's json.dump does by default (ensure_ascii): every byte outside
/// printable ASCII becomes a \uXXXX escape, characters past U+FFFF as surrogate pairs.
fn appendJsonString(out: *ArrayList(u8), a: Allocator, s: []const u8) !void {
    try out.append(a, '"');
    var i: usize = 0;
    while (i < s.len) {
        const c = s[i];
        if (c < 0x80) {
            switch (c) {
                '"' => try out.appendSlice(a, "\\\""),
                '\\' => try out.appendSlice(a, "\\\\"),
                '\n' => try out.appendSlice(a, "\\n"),
                '\r' => try out.appendSlice(a, "\\r"),
                '\t' => try out.appendSlice(a, "\\t"),
                0x08 => try out.appendSlice(a, "\\b"),
                0x0c => try out.appendSlice(a, "\\f"),
                else => if (c < 0x20 or c == 0x7f) {
                    try appendUnicodeEscape(out, a, c);
                } else {
                    try out.append(a, c);
                },
            }
            i += 1;
            continue;
        }
        var cp: u21 = 0xFFFD;
        var n: usize = 1;
        if (std.unicode.utf8ByteSequenceLength(c)) |len| {
            if (i + len <= s.len) {
                if (std.unicode.utf8Decode(s[i .. i + len])) |decoded| {
                    cp = decoded;
                    n = len;
                } else |_| {}
            }
        } else |_| {}
        if (cp > 0xFFFF) {
            const v = cp - 0x10000;
            try appendUnicodeEscape(out, a, @intCast(0xD800 + (v >> 10)));
            try appendUnicodeEscape(out, a, @intCast(0xDC00 + (v & 0x3FF)));
        } else {
            try appendUnicodeEscape(out, a, @intCast(cp));
        }
        i += n;
    }
    try out.append(a, '"');
}

fn appendUnicodeEscape(out: *ArrayList(u8), a: Allocator, unit: u16) !void {
    const hex = "0123456789abcdef";
    try out.appendSlice(a, "\\u");
    try out.append(a, hex[(unit >> 12) & 0xF]);
    try out.append(a, hex[(unit >> 8) & 0xF]);
    try out.append(a, hex[(unit >> 4) & 0xF]);
    try out.append(a, hex[unit & 0xF]);
}

fn lessStr(_: void, l: []const u8, r: []const u8) bool {
    return std.mem.lessThan(u8, l, r);
}

/// The sorted, duplicate-free copy of items (the Python set() + sorted()).
fn sortedUnique(a: Allocator, items: []const []const u8) ![]const []const u8 {
    const copy = try a.dupe([]const u8, items);
    std.mem.sort([]const u8, copy, {}, lessStr);
    var n: usize = 0;
    for (copy, 0..) |s, i| {
        if (i == 0 or !std.mem.eql(u8, s, copy[n - 1])) {
            copy[n] = s;
            n += 1;
        }
    }
    return copy[0..n];
}

// ---- network filters ----

const TypeMap = struct { from: []const u8, to: []const u8 };
const resource_types = [_]TypeMap{
    .{ .from = "script", .to = "script" },
    .{ .from = "image", .to = "image" },
    .{ .from = "stylesheet", .to = "style-sheet" },
    .{ .from = "font", .to = "font" },
    .{ .from = "media", .to = "media" },
    .{ .from = "xmlhttprequest", .to = "raw" },
    .{ .from = "subdocument", .to = "document" },
};

fn webkitType(option: []const u8) ?[]const u8 {
    for (resource_types) |t| {
        if (std.mem.eql(u8, option, t.from)) return t.to;
    }
    return null;
}

/// The url-filter for an ABP pattern, as a regular expression (Python's pattern_to_regex).
fn patternToRegex(a: Allocator, pat: []const u8) ![]const u8 {
    var out: ArrayList(u8) = .empty;
    var p = pat;
    if (std.mem.startsWith(u8, p, "||")) {
        try out.appendSlice(a, "^[^:/?#]+://([^/?#]*\\.)?");
        p = p[2..];
    } else if (std.mem.startsWith(u8, p, "|")) {
        try out.append(a, '^');
        p = p[1..];
    }
    var end = false;
    if (std.mem.endsWith(u8, p, "|")) {
        end = true;
        p = p[0 .. p.len - 1];
    }
    for (p) |c| {
        switch (c) {
            '*' => try out.appendSlice(a, ".*"),
            '^' => try out.appendSlice(a, "[^a-zA-Z0-9_.%-]"),
            '.', '+', '?', '(', ')', '[', ']', '{', '}', '\\', '|', '$' => {
                try out.append(a, '\\');
                try out.append(a, c);
            },
            else => try out.append(a, c),
        }
    }
    if (end) try out.append(a, '$');
    return out.items;
}

/// The JSON of one WebKit rule, or null when the line is not a rule we convert (Python's convert()).
fn convertLine(a: Allocator, raw: []const u8) !?[]const u8 {
    var line = trim(raw);
    if (line.len == 0 or line[0] == '!' or line[0] == '[') return null;
    if (std.mem.indexOf(u8, line, "##") != null or std.mem.indexOf(u8, line, "#@#") != null or
        std.mem.indexOf(u8, line, "#?#") != null) return null;

    var exception = false;
    if (std.mem.startsWith(u8, line, "@@")) {
        exception = true;
        line = line[2..];
    }
    var options: ArrayList([]const u8) = .empty;
    if (std.mem.indexOfScalar(u8, line, '$') != null and line[0] != '/') {
        const dollar = std.mem.lastIndexOfScalar(u8, line, '$').?;
        const opt = line[dollar + 1 ..];
        line = line[0..dollar];
        var parts = std.mem.splitScalar(u8, opt, ',');
        while (parts.next()) |p| {
            const o = trim(p);
            if (o.len > 0) try options.append(a, o);
        }
    }
    if (line.len == 0 or (line[0] == '/' and line[line.len - 1] == '/')) return null;

    // the last domain= option wins, as in the Python loop
    var has_domains = false;
    var domains: []const []const u8 = &.{};
    for (options.items) |o| {
        if (std.mem.startsWith(u8, o, "domain=")) {
            has_domains = true;
            domains = try splitBar(a, o["domain=".len..]);
        }
    }
    for (options.items) |o| {
        const supported = webkitType(o) != null or std.mem.eql(u8, o, "third-party") or std.mem.eql(u8, o, "~third-party");
        if (!supported and !std.mem.startsWith(u8, o, "domain=")) return null;
    }

    var out: ArrayList(u8) = .empty;
    try out.appendSlice(a, "{\"trigger\":{\"url-filter\":");
    try appendJsonString(&out, a, try patternToRegex(a, line));

    var types: ArrayList([]const u8) = .empty;
    for (options.items) |o| {
        if (webkitType(o)) |t| try types.append(a, t);
    }
    if (types.items.len > 0) {
        try out.appendSlice(a, ",\"resource-type\":[");
        for (try sortedUnique(a, types.items), 0..) |t, i| {
            if (i > 0) try out.append(a, ',');
            try appendJsonString(&out, a, t);
        }
        try out.append(a, ']');
    }

    // ~third-party is set after third-party, so it wins when both are given (as in the Python code)
    var load: ?[]const u8 = null;
    if (hasOption(options.items, "third-party")) load = "third-party";
    if (hasOption(options.items, "~third-party")) load = "first-party";
    if (load) |l| {
        try out.appendSlice(a, ",\"load-type\":[");
        try appendJsonString(&out, a, l);
        try out.append(a, ']');
    }

    if (has_domains) {
        var allow: ArrayList([]const u8) = .empty;
        var deny: ArrayList([]const u8) = .empty;
        for (domains) |d| {
            if (d.len > 0 and d[0] != '~') try allow.append(a, d);
            if (d.len > 0 and d[0] == '~') try deny.append(a, d[1..]);
        }
        // the Python branches reduce to: allowed domains give if-domain, denied ones give unless-domain
        if (allow.items.len > 0) try appendDomainList(&out, a, "if-domain", allow.items);
        if (deny.items.len > 0) try appendDomainList(&out, a, "unless-domain", deny.items);
    }
    try out.appendSlice(a, "},\"action\":{\"type\":");
    try appendJsonString(&out, a, if (exception) "ignore-previous-rules" else "block");
    try out.appendSlice(a, "}}");
    return out.items;
}

fn hasOption(options: []const []const u8, name: []const u8) bool {
    for (options) |o| {
        if (std.mem.eql(u8, o, name)) return true;
    }
    return false;
}

fn splitBar(a: Allocator, s: []const u8) ![]const []const u8 {
    var list: ArrayList([]const u8) = .empty;
    var parts = std.mem.splitScalar(u8, s, '|');
    while (parts.next()) |p| try list.append(a, p);
    return list.items;
}

/// "key":["*a.com","*b.com"] for the sorted, unique domains, each with a leading "*" (subdomains too).
fn appendDomainList(out: *ArrayList(u8), a: Allocator, key: []const u8, domains: []const []const u8) !void {
    var starred: ArrayList([]const u8) = .empty;
    for (domains) |d| try starred.append(a, try std.fmt.allocPrint(a, "*{s}", .{d}));
    try out.append(a, ',');
    try appendJsonString(out, a, key);
    try out.appendSlice(a, ":[");
    for (try sortedUnique(a, starred.items), 0..) |d, i| {
        if (i > 0) try out.append(a, ',');
        try appendJsonString(out, a, d);
    }
    try out.append(a, ']');
}

fn runFilters(a: Allocator, io: std.Io, outdir: []const u8, specs: []const []const u8) !void {
    var parts: ArrayList([]const u8) = .empty;
    for (specs) |spec| {
        const eq = std.mem.indexOfScalar(u8, spec, '=') orelse return usage();
        const name = spec[0..eq];

        var seen: std.StringHashMapUnmanaged(void) = .empty;
        var rules: ArrayList([]const u8) = .empty;
        var files = std.mem.splitScalar(u8, spec[eq + 1 ..], ',');
        while (files.next()) |path| {
            const data = try readList(a, io, path);
            var iter = lines(data);
            while (iter.next()) |raw| {
                const rule = (try convertLine(a, raw)) orelse continue;
                const got = try seen.getOrPut(a, rule);
                if (got.found_existing) continue;
                try rules.append(a, rule);
            }
        }

        var start: usize = 0;
        var n: usize = 0;
        while (start < rules.items.len) : (n += 1) {
            const end = @min(start + rules_per_list, rules.items.len);
            var json: ArrayList(u8) = .empty;
            try json.append(a, '[');
            for (rules.items[start..end], 0..) |rule, i| {
                if (i > 0) try json.append(a, ',');
                try json.appendSlice(a, rule);
            }
            try json.append(a, ']');
            const part = try std.fmt.allocPrint(a, "{s}-{d}", .{ name, n });
            const path = try std.fmt.allocPrint(a, "{s}/{s}.json", .{ outdir, part });
            try writeFileAt(io, path, json.items);
            std.debug.print("{d} rules written to {s}\n", .{ end - start, path });
            try parts.append(a, part);
            start = end;
        }
    }
    var list: ArrayList(u8) = .empty;
    for (parts.items) |p| {
        try list.appendSlice(a, p);
        try list.append(a, '\n');
    }
    try writeFileAt(io, try std.fmt.allocPrint(a, "{s}/lists.txt", .{outdir}), list.items);
}

// ---- element hiding ----

/// Substrings that make a selector unusable as CSS (the BAD pattern of convert-cosmetic.py).
const bad_pseudo = [_][]const u8{
    "has-text", "upward", "xpath", "matches-css", "matches-path", "others", "min-width", "max-width",
    "style",    "remove", "remove-attr", "remove-class", "nth-ancestor", "-abp-", "matches-attr",
    "watch-attr", "has",
};

fn badSelector(sel: []const u8) bool {
    if (std.mem.indexOfAny(u8, sel, "{}\\\n\r^") != null) return true;
    if (std.mem.indexOf(u8, sel, "+js(") != null) return true;
    for (bad_pseudo) |name| {
        var buf: [64]u8 = undefined;
        const needle = std.fmt.bufPrint(&buf, ":{s}(", .{name}) catch continue;
        if (std.mem.indexOf(u8, sel, needle) != null) return true;
    }
    return false;
}

fn runCosmetic(a: Allocator, io: std.Io, outdir: []const u8, paths: []const []const u8) !void {
    var generic: ArrayList([]const u8) = .empty;
    var seen_generic: std.StringHashMapUnmanaged(void) = .empty;
    // domain -> its selectors, in order; a domain's selector is listed once
    var per_domain: std.StringArrayHashMapUnmanaged(ArrayList([]const u8)) = .empty;
    var seen_domain: std.StringHashMapUnmanaged(void) = .empty;

    for (paths) |path| {
        const data = try readList(a, io, path);
        var iter = lines(data);
        while (iter.next()) |raw| {
            const s = trim(raw);
            if (s.len == 0 or s[0] == '!' or s[0] == '[') continue;
            const at = std.mem.indexOf(u8, s, "##") orelse continue;
            if (std.mem.indexOf(u8, s, "#@#") != null) continue;
            const pre = s[0..at];
            const sel = trim(s[at + 2 ..]);
            if (sel.len == 0 or badSelector(sel) or sel[0] == '+') continue;
            if (pre.len == 0) {
                const got = try seen_generic.getOrPut(a, sel);
                if (!got.found_existing) try generic.append(a, sel);
                continue;
            }
            var doms = std.mem.splitScalar(u8, pre, ',');
            while (doms.next()) |raw_d| {
                const d = try asciiLower(a, trim(raw_d));
                if (d.len == 0 or d[0] == '~' or std.mem.indexOfScalar(u8, d, '*') != null or
                    std.mem.indexOfScalar(u8, d, '/') != null) continue;
                const key = try std.fmt.allocPrint(a, "{s}\x00{s}", .{ d, sel });
                const got = try seen_domain.getOrPut(a, key);
                if (got.found_existing) continue;
                const entry = try per_domain.getOrPutValue(a, d, .empty);
                try entry.value_ptr.append(a, sel);
            }
        }
    }

    var css: ArrayList(u8) = .empty;
    for (generic.items) |sel| {
        try css.appendSlice(a, sel);
        try css.appendSlice(a, "{display:none!important}\n");
    }
    try writeFileAt(io, try std.fmt.allocPrint(a, "{s}/cosmetic-generic.css", .{outdir}), css.items);

    const keys = try a.dupe([]const u8, per_domain.keys());
    std.mem.sort([]const u8, keys, {}, lessStr);
    var tsv: ArrayList(u8) = .empty;
    var domain_selectors: usize = 0;
    for (keys) |d| {
        const sels = per_domain.get(d).?.items;
        domain_selectors += sels.len;
        try tsv.appendSlice(a, d);
        try tsv.append(a, '\t');
        for (sels) |sel| {
            try tsv.appendSlice(a, sel);
            try tsv.appendSlice(a, "{display:none!important}");
        }
        try tsv.append(a, '\n');
    }
    try writeFileAt(io, try std.fmt.allocPrint(a, "{s}/cosmetic-domains.tsv", .{outdir}), tsv.items);

    std.debug.print("generic selectors: {d}; domains: {d}; domain selectors: {d}\n", .{ generic.items.len, keys.len, domain_selectors });
}

fn asciiLower(a: Allocator, s: []const u8) ![]const u8 {
    const out = try a.alloc(u8, s.len);
    for (s, 0..) |c, i| out[i] = std.ascii.toLower(c);
    return out;
}
