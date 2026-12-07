#!/usr/bin/env bash
#
# setup.sh - interactive installer for wpe-browser
#
# Usage:
#   ./setup.sh          interactive menu
#   ./setup.sh 1|2|3    run action directly
#
# Actions:
#   1  build only
#   2  build + install to /usr/local/bin
#   3  build + install + enable systemd autostart
#
# Exit codes:
#   0 success, 1 error, 2 usage error

set -euo pipefail

# Colors (only if stdout is a terminal)
if [ -t 1 ]; then
    C_RESET=$'\033[0m'
    C_BOLD=$'\033[1m'
    C_GREEN=$'\033[32m'
    C_YELLOW=$'\033[33m'
    C_RED=$'\033[31m'
    C_CYAN=$'\033[36m'
else
    C_RESET='' C_BOLD='' C_GREEN='' C_YELLOW='' C_RED='' C_CYAN=''
fi

info()  { printf '%s[*]%s %s\n' "$C_CYAN" "$C_RESET" "$*"; }
ok()    { printf '%s[+]%s %s\n' "$C_GREEN" "$C_RESET" "$*"; }
warn()  { printf '%s[!]%s %s\n' "$C_YELLOW" "$C_RESET" "$*" >&2; }
die()   { printf '%s[x]%s %s\n' "$C_RED" "$C_RESET" "$*" >&2; exit 1; }

# Paths
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

MAKEFILE="Makefile"
UNIT_FILE="wpe-browser.service"
BIN="wpe-browser"
INSTALL_PATH="/usr/local/bin/$BIN"

# Service user
SVC_USER="wpe"
SVC_GROUP="wpe"
SVC_HOME="/home/$SVC_USER"

# Checks
need_root() {
    if [ "$(id -u)" -ne 0 ]; then
        die "this step requires root. Run with sudo."
    fi
}

need_files() {
    [ -f "$MAKEFILE" ] || die "$MAKEFILE not found in $SCRIPT_DIR"
    [ -f main.c ]       || die "main.c not found in $SCRIPT_DIR"
}

need_unit() {
    [ -f "$UNIT_FILE" ] || die "$UNIT_FILE not found in $SCRIPT_DIR"
}

# Create service user and group if missing
ensure_service_user() {
    need_root

    if getent group "$SVC_GROUP" >/dev/null 2>&1; then
        info "group '$SVC_GROUP' already exists"
    else
        info "creating group '$SVC_GROUP'"
        groupadd --system "$SVC_GROUP"
    fi

    if id -u "$SVC_USER" >/dev/null 2>&1; then
        info "user '$SVC_USER' already exists (uid=$(id -u "$SVC_USER"))"
    else
        info "creating user '$SVC_USER' with home $SVC_HOME"
        useradd --system \
            --gid "$SVC_GROUP" \
            --create-home \
            --home-dir "$SVC_HOME" \
            --shell /usr/sbin/nologin \
            --comment "WPE browser kiosk user" \
            "$SVC_USER"
    fi

    # Home dir must exist even for existing users that were created without it
    if [ ! -d "$SVC_HOME" ]; then
        info "creating home directory $SVC_HOME"
        mkdir -p "$SVC_HOME"
    fi
    chown "$SVC_USER:$SVC_GROUP" "$SVC_HOME"
    chmod 755 "$SVC_HOME"

    # XDG_RUNTIME_DIR for the user (created by systemd-logind at login,
    # but we make sure the parent directory exists and is owned correctly)
    local uid
    uid="$(id -u "$SVC_USER")"
    local runtime_dir="/run/user/$uid"
    if [ ! -d "$runtime_dir" ]; then
        info "creating $runtime_dir"
        mkdir -p "$runtime_dir"
    fi
    chown "$SVC_USER:$SVC_GROUP" "$runtime_dir"
    chmod 700 "$runtime_dir"

    ok "service user ready: $SVC_USER (uid=$uid, home=$SVC_HOME)"
}

# Actions
action_build() {
    info "building..."
    make -C "$SCRIPT_DIR"
    ok "built: $SCRIPT_DIR/$BIN"
}

action_install() {
    need_root
    ensure_service_user
    action_build
    info "installing to /usr/local/bin..."
    make -C "$SCRIPT_DIR" install
    ok "installed: $INSTALL_PATH"
}

action_enable() {
    need_root
    need_unit
    ensure_service_user
    action_build
    info "installing to /usr/local/bin..."
    make -C "$SCRIPT_DIR" install
    ok "installed: $INSTALL_PATH"
    info "installing systemd unit and enabling autostart..."
    make -C "$SCRIPT_DIR" enable
    ok "autostart enabled: systemctl status wpe-browser.service"
    info "check logs with: journalctl -u wpe-browser.service -f"
}

# Menu
show_menu() {
    cat <<EOF
${C_BOLD}wpe-browser installer${C_RESET}

  ${C_BOLD}1)${C_RESET} Build only
      compile $BIN into $SCRIPT_DIR, do not install

  ${C_BOLD}2)${C_RESET} Build + install
      compile and install to $INSTALL_PATH (requires root)
      also creates service user '$SVC_USER' if missing

  ${C_BOLD}3)${C_RESET} Build + install + autostart
      everything from option 2 plus systemd unit installation
      and 'systemctl enable --now wpe-browser.service' (requires root)

  ${C_BOLD}q)${C_RESET} Quit

EOF
}

ask_choice() {
    local choice
    read -r -p "$(printf '%sChoice [1-3, q]:%s ' "$C_BOLD" "$C_RESET")" choice
    echo "$choice"
}

confirm() {
    local prompt="$1" answer
    read -r -p "$(printf '%s%s [y/N]:%s ' "$C_YELLOW" "$prompt" "$C_RESET")" answer
    case "$answer" in
        y|Y|yes|YES) return 0 ;;
        *) return 1 ;;
    esac
}

# Main
main() {
    local mode="${1:-}"

    if [ -n "$mode" ]; then
        case "$mode" in
            1) action_build ;;
            2) action_install ;;
            3) action_enable ;;
            *) die "unknown mode: $mode (expected 1, 2 or 3)" ;;
        esac
        return
    fi

    need_files
    show_menu

    local choice
    choice="$(ask_choice)"

    case "$choice" in
        1)
            confirm "Build $BIN?" && action_build
            ;;
        2)
            confirm "Build and install to $INSTALL_PATH? (requires root)" \
                && action_install
            ;;
        3)
            confirm "Build, install and enable autostart? (requires root)" \
                && action_enable
            ;;
        q|Q)
            info "quit"
            exit 0
            ;;
        *)
            die "invalid choice: $choice"
            ;;
    esac
}

main "$@"
