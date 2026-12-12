# SPDX-License-Identifier: GPL-3.0-or-later
# [theme-1] 6.00: user-installable themes (.octotheme): the reader against hostile files, the built-in
# themes, the 5.x migration, switching, install / remove / export, the Themes page, file type
mx_ui_test(tst_themes)
# [theme-1] the review (docs/briefs/theme-1-review.md): the reviewer's hostile themes made by the test,
# the settings scenarios S1 to S7, plain text in every window, pipes, ids, sound files, PNG / WAV checks
mx_ui_test(tst_themes_review)
find_package(ZLIB REQUIRED)
target_link_libraries(tst_themes_review PRIVATE ZLIB::ZLIB)   # the test makes its PNG files row by row
