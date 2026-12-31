#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE)
sed -E -e ':loop s/PRINT\("(..*?)(.)"/PRINT\("\1",\x27\2\x27/g; tloop; s/(PRINT\(.*?)\x27\\\x27,\x27(.)\x27(.*)\)/\1\x27\\\2\x27\3\)/g; s/(PRINT\()"(.)"(.*)\)/\1\x27\2\x27\3\)/g; s/PRINT\((.*)\)/PRINT\(\1,\x27\\0\x27\,)/g; s/PRINT\((.*)\)/AI_PRINT,\1/g' "$1"
