# Bash completion for pc. The choices come from pc itself, so they always match it.
_pc() {
    COMPREPLY=()
    if [[ ${COMP_WORDS[1]} == disk ]]; then
        (( COMP_CWORD == 2 )) && compopt -o dirnames -o filenames  # bash fills in the folder
        return 0
    fi
    mapfile -t COMPREPLY < <(compgen -W "$(command pc --complete "${COMP_WORDS[@]:1:COMP_CWORD-1}" 2>/dev/null)" \
                                     -- "${COMP_WORDS[COMP_CWORD]}")
}
complete -F _pc pc
