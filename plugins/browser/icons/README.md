# Browser icons

Symbolic icons for the toolbar and the tab strip (back, forward, reload, stop/close, add, bookmark star). The paths are
from Google's Material Design icons (Apache License 2.0, https://github.com/google/material-design-icons): a thin
line weight that matches Chrome's toolbar better than the icon theme's arrows. GTK colours a `-symbolic` icon with the
widget's text colour, so one file serves the light and the dark palette.

They are found through `gtk_icon_theme_add_search_path` (`vibe_panel_open` adds this folder).
