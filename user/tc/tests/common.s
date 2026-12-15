	.local	cur
	.comm	cur,8,8
	.local	buf
	.comm	buf,100,32
	.text
	movq cur(%rip),%rax
	leaq buf+4(%rip),%rax
	.p2align 4,,10
	.p2align 3
f:	ret
	.p2align 4,,10
	.p2align 3
	.ident "GCC: test"
	.ident "x"
