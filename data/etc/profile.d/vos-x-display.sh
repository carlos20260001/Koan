# The X display x_host serves (or found already served) in this session,
# for X programs started from a shell. x_host writes it once the server
# listens; a DISPLAY already set is kept.
if [ -z "$DISPLAY" ]; then
	_vos_x_display_file="${XDG_RUNTIME_DIR:-/tmp}/vos-x-display"
	if [ -r "$_vos_x_display_file" ]; then
		read -r _vos_x_display < "$_vos_x_display_file"
		case "$_vos_x_display" in
			:[0-9]*) export DISPLAY="$_vos_x_display" ;;
		esac
		unset _vos_x_display
	fi
	unset _vos_x_display_file
fi
