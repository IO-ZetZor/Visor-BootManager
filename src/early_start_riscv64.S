/* SPDX-License-Identifier: BSD-2-Clause */
/* Adapted from GNU-EFI's crt0-efi-riscv64.S.
 * Copyright (C) 2014 Linaro Ltd. <ard.biesheuvel@linaro.org>
 * Copyright (C) 2018 Alexander Graf <agraf@suse.de>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice and this list of conditions, without modification.
 * 2. The name of the author may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 */
	.text
	.globl _start
	.type _start, @function
_start:
	/* Preserve the firmware arguments and the psABI's 16-byte alignment. */
	addi sp, sp, -32
	sd ra, 24(sp)
	sd a0, 8(sp)
	sd a1, 16(sp)
	lla a0, ImageBase
	lla a1, _DYNAMIC
	call _relocate
	bnez a0, .Lreturn
	ld a0, 8(sp)
	ld a1, 16(sp)
	call _entry
.Lreturn:
	ld ra, 24(sp)
	addi sp, sp, 32
	ret
	.size _start, . - _start

	/* Firmware can load the PE image anywhere. _relocate applies the
	 * actual ELF relocations, so the PE block contains two ABSOLUTE no-ops. */
	.section .reloc, "a", @progbits
	.long 0x1000
	.long 12
	.short 0, 0

	.section .note.GNU-stack, "", @progbits
