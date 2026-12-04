// SPDX-License-Identifier: GPL-2.0
/*
 * Kbuild cannot build a multi-object module named mtk_btif.ko from an object
 * that is itself called mtk_btif.o, so the core file is compiled through this
 * wrapper instead of being renamed.
 */
#include "mtk_btif.c"
