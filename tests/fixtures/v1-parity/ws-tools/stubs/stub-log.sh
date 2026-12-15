# Sourced by every ws-tools stub: appends one record of this call to calls.log beside the stub.
#   call<TAB>program<TAB>arg1<TAB>arg2...   the program's base name, then its argv after the name
#   env<TAB>NAME=value               each watched name that is set (STUB_WATCH, space-separated)
#   end
stub_log() {
    _log="$(dirname "$0")/calls.log"
    {
        printf 'call\t%s' "$(basename "$0")"
        for _a in "$@"; do printf '\t%s' "$_a"; done
        printf '\n'
        for _n in $STUB_WATCH; do
            eval "_set=\${$_n+x}"
            if [ "$_set" = x ]; then eval "printf 'env\t%s=%s\n' \"\$_n\" \"\$$_n\""; fi
        done
        printf 'end\n'
    } >> "$_log"
}
