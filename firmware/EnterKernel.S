// SPDX-License-Identifier: BSD-2-Clause
#include <AsmMacroLib.h>

ASM_FUNC (EnterKernel)
  mov   x9, x0
  mov   x0, x1
  mov   x1, xzr
  mov   x2, xzr
  mov   x3, xzr

  msr   daifset, #0xf
  dsb   sy
  mrs   x10, CurrentEL
  cmp   x10, #8
  b.eq  2f
  mrs   x10, sctlr_el1
  bic   x10, x10, #1
  bic   x10, x10, #4
  bic   x10, x10, #0x1000
  msr   sctlr_el1, x10
  b     3f
2:
  mrs   x10, sctlr_el2
  bic   x10, x10, #1
  bic   x10, x10, #4
  bic   x10, x10, #0x1000
  msr   sctlr_el2, x10
3:
  isb
  br    x9
