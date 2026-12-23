#!/bin/sh
# Every English message in ui/l10n/errors_en.arb must still be produced by the
# UI: ui/src/presentation/error_text.cppm finds a message by its English text,
# so a message reworded in the code but not in the catalog would quietly stay
# untranslated.
set -eu
root=$(dirname "$0")/..
missing=$(jq -r 'to_entries[] | select(.key | startswith("@") | not) | .value' \
    "$root/ui/l10n/errors_en.arb" |
    while IFS= read -r text; do
        case "$text" in
        *"{"*) # a message with an argument: its fixed start, without ": "
            needle=${text%%\{*}
            needle=${needle%: } ;;
        *) needle="\"$text\"" ;;
        esac
        grep -rqF --include='*.cpp' --include='*.cppm' -e "$needle" "$root/ui/src" ||
            echo "not found in ui/src: $text"
    done)
[ -z "$missing" ] || { echo "$missing" >&2; exit 1; }
