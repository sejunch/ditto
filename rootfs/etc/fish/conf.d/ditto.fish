# Ditto's defaults for fish, the login shell (chsh changes it).  Each is
# a default only: ~/.config/fish/config.fish and `set -U` win.

# The same PATH, language and time as /etc/profile.
set -gx PATH /usr/local/sbin /usr/local/bin /usr/lib/ditto/first /usr/sbin /usr/bin /sbin /bin /usr/lib/ditto/bin
set -q LANG; or set -gx LANG ko_KR.UTF-8
set -q TZ; or set -gx TZ KST-9
test -d $HOME/.local/bin; and fish_add_path -g $HOME/.local/bin

# No greeting.
set -g fish_greeting

if status is-interactive
    # A short prompt: user@ditto ~/folder>  (red # for root)
    function fish_prompt
        set -l last $status
        set -l mark '>'
        set -l who (set_color brgreen)
        if fish_is_root_user
            set mark '#'
            set who (set_color brred)
        end
        echo -n $who$USER(set_color normal)@ditto' '(set_color brblue)(prompt_pwd)(set_color normal)
        test $last -ne 0; and echo -n (set_color red)" [$last]"(set_color normal)
        echo -n "$mark "
    end
end
