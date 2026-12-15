	.text
	.globl _start
_start:
	movl	$len, %edx
	addq	$len2, %rax
	movq	$len - 4, %rcx
	ret
	.section .rodata
msg:	.ascii "Ditto\n"
	.set len, . - msg
	.equ len2, len * 2
words:	.long 1, 2, 3
	.set nwords, (. - words) / 4
	.byte nwords
