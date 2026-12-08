# gen-api.awk : the netchan.h -> API-reference generator proper
#
# Invoked as `awk -v prefix=... -f gen-api.awk path/to/header.h` by gen-api.sh,
# where prefix is the exported-symbol prefix as a regex alternation (the core
# header's "netchan|nc", or "ncb" for the bindings shim). Kept as a standalone
# -f file rather than embedded in a shell single-quoted string, so apostrophes
# and quotes in it are ordinary characters, not shell-quote hazards.
# Parse-check with `awk -v prefix=nc -f gen-api.awk /dev/null`, lint with
# `gawk --lint -v prefix=nc`; passing prefix keeps the lint output clean.

# HTML-escape the three characters that matter in element content.
function esc(s) {
    gsub(/&/, "\\&amp;", s)
    gsub(/</, "\\&lt;", s)
    gsub(/>/, "\\&gt;", s)
    return s
}

# A banner is held back until an item follows it, so empty sections vanish.
# A banner's first line is its heading; any further lines are an optional
# description paragraph under it, so a section can introduce itself.
function flush_banner() {
    if (pending_banner != "") {
        printf "<h2>%s</h2>\n", esc(pending_banner)
        if (pending_banner_desc != "")
            printf "<p class=\"api-section-desc\">%s</p>\n", esc(pending_banner_desc)
        pending_banner = ""
        pending_banner_desc = ""
    }
}

function emit_item(isig, name, idoc,    d) {
    flush_banner()
    printf "<section class=\"api-item\">\n"
    printf "<h3 id=\"%s\"><code>%s</code></h3>\n", name, esc(name)
    printf "<pre class=\"api-sig\">%s</pre>\n", esc(isig)
    d = idoc
    gsub(/^[ \n]+/, "", d)
    gsub(/[ \n]+$/, "", d)
    if (d != "")
        printf "<p>%s</p>\n", esc(d)
    printf "</section>\n"
}

# Strip a leading comment margin: any run of "*" and one space.
function demargin(s) {
    sub(/^[ \t]*\*+[ \t]?/, "", s)
    return s
}

BEGIN {
    in_comment = 0; is_banner = 0; doc = ""; sig = ""; pending_banner = ""
    # Which exported symbols to document. The core header uses netchan_ and
    # nc_; the bindings shim uses ncb_. Pass -v prefix=ncb to switch. The
    # alternation is built into a dynamic regex so the function-detection rule
    # below can match any configured prefix.
    if (prefix == "")
        prefix = "netchan|nc"
    fn_call_re = "(" prefix ")_[a-z0-9_]+ *\\("
    pending_banner_desc = ""
}

# --- inside a comment block ---
in_comment {
    line = $0
    if (line ~ /\*\//) {                 # comment ends here
        sub(/\*\/.*/, "", line)
        in_comment = 0
    }
    line = demargin(line)
    if (is_banner) {
        gsub(/^[ \t]+|[ \t]+$/, "", line)
        if (line != "") {
            if (banner == "")
                banner = line
            else
                banner_desc = (banner_desc == "" ? line : banner_desc " " line)
        }
    } else if (line != "" || body != "") {
        body = (body == "" ? line : body "\n" line)
    }
    if (!in_comment) {
        if (is_banner) {
            pending_banner = banner
            pending_banner_desc = banner_desc
        } else
            doc = body
    }
    next
}

# --- a comment block begins ---
/\/\*/ {
    is_banner = ($0 ~ /\/\*\*\*\*/)
    banner = ""; banner_desc = ""; body = ""
    rest = $0
    sub(/.*\/\*/, "", rest)
    in_comment = 1
    if (rest ~ /\*\//) {                 # single-line comment
        sub(/\*\/.*/, "", rest)
        in_comment = 0
    }
    rest = demargin(rest)
    gsub(/^[ \t]+|[ \t]+$/, "", rest)
    if (rest != "") {
        if (is_banner)
            banner = rest
        else
            body = rest
    }
    if (!in_comment) {
        if (is_banner) {
            pending_banner = banner
            pending_banner_desc = banner_desc
        } else
            doc = body
    }
    next
}

# --- accumulating a function declaration across lines ---
sig != "" {
    sig = sig " " $0
    if ($0 ~ /;/) {
        sub(/;.*/, "", sig)
        gsub(/[ \t]+/, " ", sig)
        gsub(/ *\( */, "(", sig)
        emit_item(sig, signame, doc)
        sig = ""; doc = ""
    }
    next
}

# --- a function declaration begins at column 0 ---
/^[A-Za-z].*[a-z0-9_]+ *\(/ && $0 ~ fn_call_re && $0 !~ /\{/ {
    signame = $0
    sub(/ *\(.*/, "", signame)
    sub(/.*[^A-Za-z0-9_]/, "", signame)
    sig = $0
    if ($0 ~ /;/) {
        sub(/;.*/, "", sig)
        gsub(/[ \t]+/, " ", sig)
        gsub(/ *\( */, "(", sig)
        emit_item(sig, signame, doc)
        sig = ""; doc = ""
    }
    next
}

# any other non-blank line ends a pending doc (e.g. a struct definition)
/[^ \t]/ { if (sig == "") doc = "" }
