#!/bin/sh
# Build and test netchan on FreeBSD locally, in a qemu VM, without CI.
#
# This boots an official FreeBSD release image under qemu (KVM-accelerated on
# Linux), copies the working tree in, and runs the test suite. The first run
# downloads the image and provisions SSH access over the VM's console. Later
# runs just boot and connect over SSH.
#
# USAGE:
#   tools/freebsd-vm.sh setup      # one-time: fetch, verify, provision the image
#   tools/freebsd-vm.sh up         # boot the VM headless in the background
#   tools/freebsd-vm.sh test       # copy the tree in and run the full suite
#   tools/freebsd-vm.sh ssh [cmd]  # run a command (or open a shell) in the VM
#   tools/freebsd-vm.sh down       # power the VM off
#   tools/freebsd-vm.sh status     # is it running, is SSH up
#
# A plain "tools/freebsd-vm.sh" with no argument runs: setup, up, test.
#
# Requirements on the host: qemu-system-x86_64, socat, expect is not needed.
# KVM (/dev/kvm) is used when present; without it the VM still runs, slower.
# The image and VM state live under $NETCHAN_FBSD_VMDIR (default
# ~/.cache/netchan-freebsd-vm) and are disposable: delete that directory to
# start over.
#
# BUGS, Missing Features:
#   - Linux host only (KVM, socat console). A different host OS needs its own
#     accelerator and console plumbing.
#   - The one-time provisioning drives the VM's video console by sending
#     keystrokes through the qemu monitor. It waits on fixed timers rather than
#     watching the screen, so a very slow first boot can need a second "setup".

set -eu

REL="${NETCHAN_FBSD_REL:-14.5-RELEASE}"
ARCH=amd64
IMG="FreeBSD-${REL}-${ARCH}.qcow2"
MIRROR="${NETCHAN_FBSD_MIRROR:-https://download.freebsd.org/releases/VM-IMAGES/${REL}/${ARCH}/Latest}"
VMDIR="${NETCHAN_FBSD_VMDIR:-$HOME/.cache/netchan-freebsd-vm}"
SSH_PORT="${NETCHAN_FBSD_SSH_PORT:-2222}"
HTTP_PORT="${NETCHAN_FBSD_HTTP_PORT:-18080}"
MEM="${NETCHAN_FBSD_MEM:-2048}"
SMP="${NETCHAN_FBSD_SMP:-4}"
DISK_SIZE="${NETCHAN_FBSD_DISK:-10G}"

KEY="$VMDIR/id_vm"
DISK="$VMDIR/$IMG"
CONSOLE="$VMDIR/console.sock"
MONITOR="$VMDIR/monitor.sock"
PIDFILE="$VMDIR/qemu.pid"

# Repo root is the parent of this script's directory.
ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)

SSH_OPTS="-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
-o ConnectTimeout=6 -o BatchMode=yes"

say() { printf '%s\n' "$*" >&2; }
die() { printf 'freebsd-vm: %s\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

sha256_of() {
    if have sha256sum; then sha256sum "$1" | cut -d' ' -f1
    elif have shasum; then shasum -a 256 "$1" | cut -d' ' -f1
    else openssl dgst -sha256 "$1" | sed 's/.*= //'; fi
}

vm_ssh() {
    # shellcheck disable=SC2086
    ssh -i "$KEY" -p "$SSH_PORT" $SSH_OPTS root@127.0.0.1 "$@"
}

vm_running() {
    [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null
}

ssh_up() {
    vm_ssh true 2>/dev/null
}

wait_ssh() {
    # $1 = seconds to wait
    _n=$(( ${1:-120} / 4 ))
    while [ "$_n" -gt 0 ]; do
        ssh_up && return 0
        sleep 4
        _n=$((_n - 1))
    done
    return 1
}

fetch_to() {
    # $1 url, $2 dest
    if have curl; then curl -fsSL --max-time 1800 -o "$2" "$1"
    elif have wget; then wget -q -O "$2" "$1"
    else die "need curl or wget"; fi
}

download_image() {
    [ -f "$DISK" ] && return 0
    mkdir -p "$VMDIR"
    say "downloading $IMG.xz ..."
    fetch_to "$MIRROR/CHECKSUM.SHA256" "$VMDIR/CHECKSUM.SHA256"
    fetch_to "$MIRROR/$IMG.xz" "$VMDIR/$IMG.xz"
    want=$(grep -F "($IMG.xz)" "$VMDIR/CHECKSUM.SHA256" | sed 's/.*= //')
    got=$(sha256_of "$VMDIR/$IMG.xz")
    [ "$want" = "$got" ] || die "checksum mismatch on $IMG.xz"
    say "checksum ok; extracting ..."
    xz -dk -T0 "$VMDIR/$IMG.xz"
    qemu-img resize "$DISK" "$DISK_SIZE" >/dev/null
}

ensure_key() {
    [ -f "$KEY" ] && return 0
    ssh-keygen -t ed25519 -N '' -C netchan-freebsd-vm -f "$KEY" >/dev/null
}

accel() { [ -w /dev/kvm ] && printf -- '-accel kvm' || printf -- '-accel tcg'; }

boot() {
    vm_running && return 0
    [ -f "$DISK" ] || die "no image; run 'setup' first"
    rm -f "$CONSOLE" "$MONITOR"
    say "booting FreeBSD $REL ..."
    # shellcheck disable=SC2046
    qemu-system-x86_64 \
        $(accel) -m "$MEM" -smp "$SMP" \
        -drive file="$DISK",if=virtio,format=qcow2 \
        -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:"$SSH_PORT"-:22 \
        -serial unix:"$CONSOLE",server=on,wait=off \
        -monitor unix:"$MONITOR",server=on,wait=off \
        -display none -pidfile "$PIDFILE" -daemonize
}

# ---- one-time provisioning over the video console ----------------------------

mon() { printf '%s\n' "$1" | socat - UNIX-CONNECT:"$MONITOR" >/dev/null; }

# Type a string at the guest console as qemu monitor sendkey events.
contype() {
    _s=$1 _i=0
    while [ "$_i" -lt "${#_s}" ]; do
        _c=$(printf '%s' "$_s" | cut -c $((_i + 1)))
        case "$_c" in
            [a-z]) mon "sendkey $_c" ;;
            [A-Z]) mon "sendkey shift-$(printf '%s' "$_c" | tr 'A-Z' 'a-z')" ;;
            [0-9]) mon "sendkey $_c" ;;
            ' ') mon "sendkey spc" ;;
            '-') mon "sendkey minus" ;;
            '_') mon "sendkey shift-minus" ;;
            '=') mon "sendkey equal" ;;
            '/') mon "sendkey slash" ;;
            '.') mon "sendkey dot" ;;
            ':') mon "sendkey shift-semicolon" ;;
            ';') mon "sendkey semicolon" ;;
            *) die "contype: unmapped character '$_c'" ;;
        esac
        _i=$((_i + 1))
    done
    mon "sendkey ret"
}

provision() {
    ssh_up && { say "already provisioned"; return 0; }
    say "first-boot provisioning over the console (about a minute) ..."

    pub=$(cat "$KEY.pub")
    cat > "$VMDIR/p.sh" <<EOF
#!/bin/sh
mkdir -p /root/.ssh && chmod 700 /root/.ssh
cat > /root/.ssh/authorized_keys <<KEY
$pub
KEY
chmod 600 /root/.ssh/authorized_keys
sysrc sshd_enable=YES
grep -q '^PermitRootLogin' /etc/ssh/sshd_config || \
    echo 'PermitRootLogin prohibit-password' >> /etc/ssh/sshd_config
service sshd onestart >/dev/null 2>&1 || service sshd start >/dev/null 2>&1
ifconfig vtnet0 | grep -q 'inet ' || dhclient vtnet0 >/dev/null 2>&1 &
touch /tmp/PROVISIONED
sync
EOF
    cat > "$VMDIR/serve.sh" <<EOF
#!/bin/sh
printf 'HTTP/1.0 200 OK\r\nConnection: close\r\n\r\n'
cat "$VMDIR/p.sh"
EOF
    chmod +x "$VMDIR/serve.sh"

    socat TCP-LISTEN:"$HTTP_PORT",reuseaddr,fork,bind=127.0.0.1 \
        EXEC:"$VMDIR/serve.sh" >/dev/null 2>&1 &
    _httpd=$!
    trap 'kill "$_httpd" 2>/dev/null' EXIT

    sleep 55                       # let the first boot reach the login prompt
    contype "root"                 # log in (no password on the console)
    sleep 3
    contype "fetch -o /tmp/p http://10.0.2.2:$HTTP_PORT/p; sh /tmp/p"

    if wait_ssh 120; then
        say "provisioned; SSH is up"
    else
        kill "$_httpd" 2>/dev/null || true
        die "provisioning did not bring SSH up; try 'setup' again"
    fi
    kill "$_httpd" 2>/dev/null || true
    trap - EXIT
}

# ---- copy the tree and build -------------------------------------------------

run_tests() {
    ssh_up || die "VM is not reachable over SSH; run 'up' first"
    say "copying the working tree into the VM ..."
    tar czf - -C "$ROOT" \
        --exclude=.git --exclude=_build --exclude=_out \
        --exclude=docs/_site --exclude='docs/_site-drafts' \
        --exclude=docs/.build --exclude=docs/public \
        --exclude='docs/content/api' \
        --exclude='docs/content/bindings-reference' \
        --exclude=netchan_test --exclude='*.o' --exclude='*.ppu' \
        --exclude=compile_commands.json . \
    | vm_ssh 'rm -rf /root/netchan && mkdir -p /root/netchan && \
              tar -C /root/netchan -xzf -'

    vm_ssh 'command -v gmake >/dev/null 2>&1 || \
        env ASSUME_ALWAYS_YES=yes pkg install -y gmake >/dev/null 2>&1' \
        || die "could not install gmake in the VM"

    say "=== cc-only build (Makefile.simple) ==="
    vm_ssh 'cd /root/netchan && gmake -f Makefile.simple clean >/dev/null 2>&1; \
            gmake -f Makefile.simple check'

    say "=== full build and test suite (gmake run-tests) ==="
    vm_ssh 'cd /root/netchan && gmake run-tests 2>&1 | \
            grep -E "tests passed|all checks passed|FAIL|error:" '
    say "=== FreeBSD $REL: build and tests complete ==="
}

# ---- subcommands -------------------------------------------------------------

cmd=${1:-all}
[ "$#" -gt 0 ] && shift || true

case "$cmd" in
    setup)
        have qemu-system-x86_64 || die "qemu-system-x86_64 not found"
        have socat || die "socat not found"
        download_image
        ensure_key
        boot
        provision
        ;;
    up)
        boot
        wait_ssh 120 || die "VM booted but SSH did not come up"
        say "SSH ready on port $SSH_PORT"
        ;;
    test)
        vm_running || { boot; wait_ssh 120 || die "SSH did not come up"; }
        run_tests
        ;;
    ssh)
        ssh_up || die "VM is not reachable; run 'up' first"
        if [ "$#" -gt 0 ]; then vm_ssh "$@"; else
            # shellcheck disable=SC2086
            ssh -i "$KEY" -p "$SSH_PORT" $SSH_OPTS -t root@127.0.0.1
        fi
        ;;
    down)
        if ssh_up; then vm_ssh 'poweroff' >/dev/null 2>&1 || true; fi
        say "powering off"
        ;;
    status)
        vm_running && say "qemu: running (pid $(cat "$PIDFILE"))" \
                   || say "qemu: not running"
        ssh_up && say "ssh: up" || say "ssh: down"
        ;;
    all)
        have qemu-system-x86_64 || die "qemu-system-x86_64 not found"
        have socat || die "socat not found"
        download_image
        ensure_key
        boot
        provision
        run_tests
        ;;
    *)
        die "unknown command '$cmd' (setup|up|test|ssh|down|status)"
        ;;
esac
