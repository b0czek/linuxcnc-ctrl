#!/bin/bash
# LinuxCNC does not start with pocket offsets it cannot use: task's
# interpreter refuses [POCKET_3] when [EMCIO]POCKETS = 2, and says why.
# ../interp/pocket-offsets covers each reason through the same interpreter.

cp -f ../pocket-offsets-task/tool.tbl.original tool.tbl
rm -f sim.var

../tool-wear-common/make-ini.sh lathe.ini
sed -i '/^\[EMCIO\]$/a POCKETS = 2' lathe.ini
printf '\n[POCKET_3]\nX_OFFSET = 1\n' >> lathe.ini

if linuxcnc -r lathe.ini > out.log 2>&1; then
    echo "LinuxCNC started with [POCKET_3] and POCKETS = 2" >&2
    exit 1
fi
if ! grep -qF "[POCKET_3]: not a pocket; [EMCIO]POCKETS = 2 gives pockets 1 to 2" out.log; then
    echo "LinuxCNC did not start, but did not give the reason" >&2
    cat out.log >&2
    exit 1
fi
if grep -q "^test-ui: started" out.log; then
    echo "the display saw LinuxCNC start" >&2
    exit 1
fi
