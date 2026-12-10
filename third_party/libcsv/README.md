# libcsv 3.0.3 (vendored)

`csv.h` and `libcsv.c` are libcsv 3.0.3 by Robert Gamble, unmodified. They
are used by `roster-clean` (src/csv_libcsv.c); `roster-validate` still uses
its own reader (src/csv.c).

- Upstream: https://github.com/rgamble/libcsv
- Copied from the Debian/Ubuntu source package:
  `libcsv_3.0.3+dfsg.orig.tar.gz`, SHA-256
  `06fddfaca720a4be7603bad63eb1833bca5b6c5a69b42b1c518a02cda2a73aef`
  (the `+dfsg` repack removes only generated documentation; the two source
  files are as released).
- License: GNU LGPL 2.1 or later, see `COPYING.LESSER`. Linking it statically
  into a program means the program's users must be able to relink it with a
  modified libcsv: keep the object files (or the sources, as here) available
  to anyone who receives the program.

The files are compiled as they are, without the project's warning flags
(libcsv.c has one harmless unused-variable warning). Do not edit them here;
to upgrade, replace both files and update the checksum above.
