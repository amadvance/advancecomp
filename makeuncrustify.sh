#!/bin/sh

find lib -type f \( -name '*.c' -o -name '*.h' \) | uncrustify -c uncrustify.cfg --replace --no-backup -F -

ls *.cc *.h  | uncrustify -c uncrustify.cfg --replace --no-backup -F -
