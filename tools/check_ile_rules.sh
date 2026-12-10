#!/bin/sh
# Check the IBM i portability rules described in src/rv.h:
#  - every data module starts with #pragma convert(819) (ASCII literals on ILE);
#  - data modules call no C library function that interprets text in the
#    job's (EBCDIC) character set;
#  - every source file is plain ASCII, so it survives conversion to the
#    compile job's CCSID unchanged.
cd "$(dirname "$0")/.." || exit 2
status=0
DATA="util.c tables.c decode.c csv.c csv_libcsv.c regex.c json.c transform.c config.c dedup.c validate.c"
for f in $DATA; do
    if ! grep -q '^#pragma convert(819)' "src/$f"; then
        echo "src/$f: missing #pragma convert(819)"; status=1
    fi
    if grep -nE '\b(printf|fprintf|sprintf|snprintf|vsnprintf|puts|fputs|perror|strerror|atoi|atol|strtol|strtoul|strtod|sscanf|isdigit|isalpha|isalnum|isspace|isupper|islower|isprint|ispunct|toupper|tolower|strcasecmp|strncasecmp|fopen|setlocale)[[:space:]]*\(' "src/$f"; then
        echo "src/$f: uses a text-interpreting C library function (see src/rv.h)"; status=1
    fi
done
for f in io.c msg.c cli.c clean_cli.c ile_entry.c ile_clob.sqlc; do
    if grep -q '^#pragma convert' "src/$f"; then
        echo "src/$f: native module must not use #pragma convert"; status=1
    fi
done
if LC_ALL=C grep -nP '[^\x00-\x7F]' src/*.c src/*.h src/*.sqlc; then
    echo "non-ASCII characters in source (use \\x escapes)"; status=1
fi
[ $status -eq 0 ] && echo "ILE portability rules: ok"
exit $status
