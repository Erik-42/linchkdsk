_linchkdsk()
{
    local cur prev
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD-1]}"
    local opts="/scan /offlinescan /spotfix /f /r /x /v /i /c /b /l: --replay --undo --secure-rebuild --raw-info --help"

    case "$prev" in
        --undo)
            COMPREPLY=( $(compgen -W "1 2 3 4 5" -- "$cur") )
            return 0;;
    esac

    if [[ "$cur" == -* || "$cur" == /* ]]; then
        COMPREPLY=( $(compgen -W "$opts" -- "$cur") )
        return 0
    fi

    # device paths
    COMPREPLY=( $(compgen -f -- "$cur") )
}
complete -o default -F _linchkdsk linchkdsk
