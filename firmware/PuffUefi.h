// SPDX-License-Identifier: BSD-2-Clause
#include <Library/BaseLib.h>

typedef BASE_LIBRARY_JUMP_BUFFER jmp_buf[1];
#define setjmp(Buffer) SetJump (Buffer)
#define longjmp(Buffer, Value) LongJump ((Buffer), (Value))
