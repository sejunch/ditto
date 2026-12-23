# pkg: Ditto's installer of Linux programs (rootfs/bin/pkg)
set -l cmds install remove search show update list
complete -c pkg -f
complete -c pkg -n "not __fish_seen_subcommand_from $cmds" -a install -d '받아서 깔기'
complete -c pkg -n "not __fish_seen_subcommand_from $cmds" -a remove -d '지우기'
complete -c pkg -n "not __fish_seen_subcommand_from $cmds" -a search -d '찾기'
complete -c pkg -n "not __fish_seen_subcommand_from $cmds" -a show -d '설명 보기'
complete -c pkg -n "not __fish_seen_subcommand_from $cmds" -a update -d '목록 새로 받기'
complete -c pkg -n "not __fish_seen_subcommand_from $cmds" -a list -d '깔린 것'
# names from apt's lists (the installed ones for remove)
complete -c pkg -n "__fish_seen_subcommand_from install show" -a "(apt-cache --no-generate pkgnames (commandline -ct) 2>/dev/null | head -n 200)"
complete -c pkg -n "__fish_seen_subcommand_from remove" -a "(dpkg-query -W -f '\${Package}\n' 2>/dev/null)"
