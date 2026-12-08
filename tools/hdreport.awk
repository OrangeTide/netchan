# hdreport.awk -- generate HARDEN-REPORT.md from a HARDEN.md ledger.
# Usage: awk -f hdreport.awk HARDEN.md > HARDEN-REPORT.md
#        awk -v prev=HARDEN/archive/HARDEN-REPORT-<stamp>.md -f hdreport.awk HARDEN.md > HARDEN-REPORT.md
# Dependency-free. Reads the ```harden fenced block, validates it, and prints the top sheet.
# With -v prev=<path to the report being replaced>, it also fills "replaces:" and the
# "Since the archived report" delta by comparing against that report's embedded ledger.
# Validation failures print to stderr with a FAULT line and exit non-zero; fix the ledger first.
#
# Deterministic but for the stamp. The ledger-hash is a cheap sum, not cryptographic; it only
# needs to change when the ledger changes, to make a stale report visible.

BEGIN {
    FS = "\t"
    inblock = 0
    sawheader = 0
    nrows = 0
    title = ""
    order["BLOCK"]=1; order["HOLD"]=2; order["WARN"]=3; order["NOTE"]=4; order["OPP"]=5
    valid_sev["BLOCK"]=1; valid_sev["HOLD"]=1; valid_sev["WARN"]=1; valid_sev["NOTE"]=1; valid_sev["OPP"]=1
    valid_state["OPEN"]=1; valid_state["FIXED"]=1; valid_state["ACCEPTED"]=1; valid_state["RETIRED"]=1
    faults = 0
}

FNR == 1 { srcfile = FILENAME }

# The ledger file's own H1 heading becomes the report title. Outside the block only, first wins.
!inblock && title == "" && /^# / { title = substr($0, 3) }

/^```harden[ \t]*$/ { inblock = 1; next }
inblock && /^```[ \t]*$/ { inblock = 0; next }

inblock {
    hashsum += length($0)
    for (i = 1; i <= length($0); i++) hashsum += (i % 7) * index("0123456789abcdefABCDEF-:;/._", substr($0,i,1))
    if (!sawheader) {
        if ($1 != "id") fault("first ledger line is not the header (id ...)")
        rawhdr = $0
        sawheader = 1
        next
    }
    if (NF != 9) { fault("row " $1 ": has " NF " columns, need 9"); next }
    id=$1; sev=$2; state=$3; area=$4; claim=$5; where=$6; fals=$7; back=$8; fwd=$9
    if (!(sev in valid_sev)) fault("row " id ": bad sev '" sev "'")
    if (!(state in valid_state)) fault("row " id ": bad state '" state "'")
    if (fals == "") fault("row " id ": empty falsifier (a row with no falsifier is refused)")
    if (id in seen) fault("row " id ": duplicate id")
    seen[id] = 1

    n = ++nrows
    r_id[n]=id; r_sev[n]=sev; r_state[n]=state; r_area[n]=area
    r_claim[n]=claim; r_where[n]=where; r_fwd[n]=fwd; r_raw[n]=$0
    cnt[sev,state]++
    cnt_all[sev]++
}

END {
    if (faults > 0) {
        printf("FAULT: %d ledger problem(s); report not generated.\n", faults) > "/dev/stderr"
        exit 1
    }
    if (!sawheader) {
        print "FAULT: no ```harden block found." > "/dev/stderr"
        exit 1
    }
    if (title == "") title = "HARDEN"
    if (prev != "") read_prev()

    "date -u +%Y%m%d-%H%M%S" | getline stamp
    "date -u +%Y-%m-%d" | getline today

    openblock = cnt["BLOCK","OPEN"] + 0
    openhold  = cnt["HOLD","OPEN"] + 0
    openopp   = cnt["OPP","OPEN"] + 0
    fixed = 0
    for (s in valid_sev) fixed += cnt[s,"FIXED"] + 0

    # --- header ---
    printf("# HARDEN report: %s\n", title)
    print ""
    printf("stamp: %s\n", stamp)
    printf("ledger-hash: %x\n", hashsum % 4294967296)
    printf("source: %s (the ledger block)\n", srcfile)
    if (prev != "") printf("replaces: %s\n", prev)
    print ""

    # --- top sheet ---
    print "## Top sheet"
    print ""
    printf("As of %s UTC: **%d open BLOCK**, **%d open HOLD**, %d open opportunities, %d fixed.\n", today, openblock, openhold, openopp, fixed)
    print "An open BLOCK breaks a contract the project states today; an open HOLD needs a reader before it is a risk or not."
    print ""
    print "### Actions"
    print ""
    # Open rows that need a decision: BLOCK, HOLD, then OPP. WARN and NOTE are real and counted
    # below, but they do not go in Actions; the list stays the set a reader must act on.
    for (pass = 1; pass <= 5; pass++) {
        if (pass == 3 || pass == 4) continue   # skip WARN, NOTE
        for (n = 1; n <= nrows; n++) {
            if (r_state[n] != "OPEN") continue
            if (order[r_sev[n]] != pass) continue
            printf("- **%s %s** (%s): %s  \n", r_sev[n], r_id[n], r_area[n], r_claim[n])
            printf("  where: `%s`; writers: %s\n", r_where[n], r_fwd[n] == "" ? "-" : r_fwd[n])
        }
    }
    print ""
    print "### Since the archived report"
    print ""
    if (prev == "") {
        print "- (first report; no predecessor to compare)"
    } else {
        ndelta = 0
        for (n = 1; n <= nrows; n++) {
            id = r_id[n]
            if (!(id in prev_seen))
                delta[++ndelta] = "- " id " added (" r_sev[n] " " r_state[n] ")"
            else if (prev_sev[id] != r_sev[n] || prev_state[id] != r_state[n])
                delta[++ndelta] = "- " id " " r_sev[n] " " r_state[n] " (was " prev_sev[id] " " prev_state[id] ")"
        }
        for (i = 1; i <= prev_n; i++) {
            id = prev_ids[i]
            if (!(id in seen))
                delta[++ndelta] = "- " id " removed (was in the archived report, gone from the ledger)"
        }
        if (ndelta == 0) print "- no change in ids, severities or states since the archived report"
        else for (i = 1; i <= ndelta; i++) print delta[i]
    }
    print ""

    # --- counts ---
    print "## Counts"
    print ""
    print "| sev | OPEN | FIXED | ACCEPTED | RETIRED | all |"
    print "|---|---|---|---|---|---|"
    split("BLOCK HOLD WARN NOTE OPP", sevs, " ")
    total = 0
    for (i = 1; i <= 5; i++) {
        s = sevs[i]
        printf("| %s | %d | %d | %d | %d | %d |\n", s,
               cnt[s,"OPEN"]+0, cnt[s,"FIXED"]+0, cnt[s,"ACCEPTED"]+0, cnt[s,"RETIRED"]+0, cnt_all[s]+0)
        total += cnt_all[s] + 0
    }
    printf("| all | | | | | %d |\n", total)
    print ""

    # --- every finding, one line ---
    print "## Every finding, one line"
    print ""
    # All rows in id order, open and closed, so nothing is hidden and a closed id stays visible.
    for (n = 1; n <= nrows; n++) {
        printf("- %s %s %s [%s]: %s (`%s`)\n",
               r_id[n], r_sev[n], r_state[n], r_area[n], r_claim[n], r_where[n])
    }
    print ""

    # --- how to read ---
    print "## How to read this, and how to check it"
    print ""
    print "- Three layers: this top sheet (judged, for a decision), the ledger below and in the source"
    print "  file (judged, one row per finding), and the sources each row names in its `back` column"
    print "  (observed: reports, harness runs, quotes). Follow `back` to the evidence, `fwd` to the plan."
    print "- To check this report is current, regenerate it from the ledger and diff, ignoring the stamp"
    print "  and ledger-hash lines; any difference means the ledger moved and the report is stale."
    print "- The ledger is well formed when every row has nine columns, a non-empty falsifier, and an"
    print "  id that is never reused; the generator refuses it otherwise (a FAULT)."
    print ""

    # --- embedded ledger ---
    print "## The ledger this report was drawn from"
    print ""
    print "```harden"
    print rawhdr
    for (n = 1; n <= nrows; n++) print r_raw[n]
    print "```"
}

# Parse the previous report's embedded ```harden block into prev_sev/prev_state/prev_ids.
function read_prev(   line, nf, a, pin, phdr) {
    pin = 0; phdr = 0; prev_n = 0
    while ((getline line < prev) > 0) {
        if (line ~ /^```harden[ \t]*$/) { pin = 1; continue }
        if (pin && line ~ /^```[ \t]*$/) break
        if (pin) {
            if (!phdr) { phdr = 1; continue }   # skip the column header row
            nf = split(line, a, "\t")
            if (nf >= 3) {
                prev_sev[a[1]] = a[2]
                prev_state[a[1]] = a[3]
                prev_ids[++prev_n] = a[1]
                prev_seen[a[1]] = 1
            }
        }
    }
    close(prev)
}

function fault(msg) {
    printf("  %s\n", msg) > "/dev/stderr"
    faults++
}
