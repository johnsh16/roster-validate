#!/QOpenSys/usr/bin/sh
# Build roster-validate on IBM i with the ILE C compiler.
#
#   ibmi/build.sh LIBRARY            (from the repository folder on the IFS)
#
# Run it from QSH (STRQSH) or an SSH/PASE shell. It creates:
#   LIBRARY/RSTVALID   the program behind ROSTER_VALIDATE (IFS files)
#   LIBRARY/RSTVALCLOB the program behind ROSTER_VALIDATE_CLOB (CLOB in,
#                      error CSV back as a CLOB)
#   LIBRARY/RSTVALCLI  a command-line version, for testing from QSH:
#                      CALL LIBRARY/RSTVALCLI PARM('-c' '/cfg.json' '-e' '/err.csv' '/in.csv')
#   LIBRARY/RSTCLEAN   roster-clean: the cleaned file only, no error CSV, with
#                      the records read by libcsv (third_party/libcsv):
#                      CALL LIBRARY/RSTCLEAN PARM('-c' '/cfg.json' '-o' '/out.csv' '/in.csv')
# and leaves compile listings in the spool (OUTPUT(*PRINT)).
#
# Compile options, and why:
#   SYSIFCOPT(*IFS64IO)     IFS file I/O with 64-bit offsets (files over 2 GB)
#   TERASPACE(*YES *TSIFC)  malloc() uses teraspace: allocations over 16 MB
#                           (the duplicate table for very large files)
#   TGTCCSID(37)            literals in the native modules (io.c, msg.c, cli.c,
#                           ile_entry.c) are EBCDIC; the data modules switch
#                           their own literals to ASCII with #pragma convert(819)
#   DBGVIEW(*SOURCE)        debuggable with STRDBG
set -e
LIB=${1:?usage: ibmi/build.sh LIBRARY}
HERE=$(cd "$(dirname "$0")/.." && pwd)
SRC="$HERE/src"
LIBCSV="$HERE/third_party/libcsv"

# The sources are plain ASCII; make sure the IFS knows it, whatever tool
# copied them here.
for f in "$SRC"/*.c "$SRC"/*.h "$SRC"/*.sqlc "$LIBCSV"/*.c "$LIBCSV"/*.h; do
    setccsid 819 "$f"
done

OPTS="SYSIFCOPT(*IFS64IO) TERASPACE(*YES *TSIFC) TGTCCSID(37) DBGVIEW(*SOURCE) OPTIMIZE(30) OUTPUT(*PRINT) INCDIR('$SRC')"

cmod() { # MODULE file.c
    echo "CRTCMOD $LIB/$1 <- $2"
    system "CRTCMOD MODULE($LIB/$1) SRCSTMF('$SRC/$2') $OPTS"
}

cmod RVUTIL    util.c
cmod RVIO      io.c
cmod RVTABLES  tables.c
cmod RVDECODE  decode.c
cmod RVCSV     csv.c
cmod RVREGEX   regex.c
cmod RVJSON    json.c
cmod RVXFORM   transform.c
cmod RVCONFIG  config.c
cmod RVDEDUP   dedup.c
cmod RVVALID   validate.c
cmod RVMSG     msg.c
cmod RVENTRY   ile_entry.c
cmod RVCLI     cli.c

# roster-clean. libcsv.c is compiled as it is: its only literals are libcsv's
# error texts, which this program does not use, so it needs no
# #pragma convert; it works on the UTF-8 bytes with numeric constants.
OPTS_LIBCSV="SYSIFCOPT(*IFS64IO) TERASPACE(*YES *TSIFC) TGTCCSID(37) DBGVIEW(*SOURCE) OPTIMIZE(30) OUTPUT(*PRINT) INCDIR('$SRC' '$LIBCSV')"
echo "CRTCMOD $LIB/RVLIBCSV <- third_party/libcsv/libcsv.c"
system "CRTCMOD MODULE($LIB/RVLIBCSV) SRCSTMF('$LIBCSV/libcsv.c') $OPTS_LIBCSV"
echo "CRTCMOD $LIB/RVCSVLC <- csv_libcsv.c"
system "CRTCMOD MODULE($LIB/RVCSVLC) SRCSTMF('$SRC/csv_libcsv.c') $OPTS_LIBCSV"
cmod RVCLEAN   clean_cli.c

# The CLOB entry point has embedded SQL: the SQL precompiler turns it into C
# and compiles that with the same options (COMPILEOPT). COMMIT(*NONE): it
# only reads and builds LOBs, it changes no table.
echo "CRTSQLCI $LIB/RVCLOB <- ile_clob.sqlc"
system "CRTSQLCI OBJ($LIB/RVCLOB) SRCSTMF('$SRC/ile_clob.sqlc') OBJTYPE(*MODULE) COMMIT(*NONE) DBGVIEW(*SOURCE) OUTPUT(*PRINT) COMPILEOPT('SYSIFCOPT(*IFS64IO) TERASPACE(*YES *TSIFC) OPTIMIZE(30) INCDIR(''$SRC'')')"

CORE="$LIB/RVUTIL $LIB/RVIO $LIB/RVTABLES $LIB/RVDECODE $LIB/RVCSV $LIB/RVREGEX $LIB/RVJSON $LIB/RVXFORM $LIB/RVCONFIG $LIB/RVDEDUP $LIB/RVVALID $LIB/RVMSG"

# ACTGRP(*NEW): every call starts clean and all storage is released when it
# returns, even after an unexpected failure.
echo "CRTPGM $LIB/RSTVALID"
system "CRTPGM PGM($LIB/RSTVALID) MODULE($LIB/RVENTRY $CORE) ENTMOD($LIB/RVENTRY) ACTGRP(*NEW) TEXT('Roster CSV validation (SQL external procedure)') REPLACE(*YES)"
# ACTGRP(*CALLER) for the CLOB program: the error CLOB goes back as a
# locator, and a locator is freed when the activation group that made it
# ends, so it must be made in the caller's. The program frees everything
# it allocates, and resets its static storage on every call.
echo "CRTPGM $LIB/RSTVALCLOB"
system "CRTPGM PGM($LIB/RSTVALCLOB) MODULE($LIB/RVCLOB $CORE) ENTMOD($LIB/RVCLOB) ACTGRP(*CALLER) TEXT('Roster CSV validation, CLOB in and out (SQL proc)') REPLACE(*YES)"
echo "CRTPGM $LIB/RSTVALCLI"
system "CRTPGM PGM($LIB/RSTVALCLI) MODULE($LIB/RVCLI $CORE) ENTMOD($LIB/RVCLI) ACTGRP(*NEW) TEXT('Roster CSV validation (command line)') REPLACE(*YES)"

echo "CRTPGM $LIB/RSTCLEAN"
system "CRTPGM PGM($LIB/RSTCLEAN) MODULE($LIB/RVCLEAN $LIB/RVCSVLC $LIB/RVLIBCSV $CORE) ENTMOD($LIB/RVCLEAN) ACTGRP(*NEW) TEXT('Roster CSV cleaning only, libcsv reader (command line)') REPLACE(*YES)"

echo "Built $LIB/RSTVALID, $LIB/RSTVALCLOB, $LIB/RSTVALCLI and $LIB/RSTCLEAN. Register the procedures with ibmi/create_procedure.sql."
