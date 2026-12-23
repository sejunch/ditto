# linux: run a Linux program (rootfs/bin/linux)
complete -c linux -s h -l help
complete -c linux -l root -d '관리자(root)로'
complete -c linux -x -a "(__fish_complete_subcommand)"
