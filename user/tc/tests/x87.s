	.text
f:
	fldt	16(%rsp)
	fstpt	(%rdi)
	flds	(%rax)
	fldl	8(%rbx,%rcx,8)
	fildq	(%rsp)
	filds	2(%rsp)
	fildl	foo(%rip)
	fistpq	(%rsp)
	fistpl	(%rsp)
	fistps	(%rsp)
	fisttpq	8(%rsp)
	fstps	(%rsi)
	fstpl	(%rsi)
	fadds	(%rax)
	faddl	(%rax)
	fimuls	(%rax)
	fdivrl	(%rax)
	fld	%st(0)
	fld	%st(3)
	fstp	%st(0)
	fstp	%st(1)
	fxch	%st(1)
	fxch
	fucomi	%st(1), %st
	fucomip	%st(1), %st
	fcomi	%st(2), %st
	fcomip	%st(1), %st
	faddp	%st, %st(1)
	faddp
	fmulp	%st, %st(2)
	fsubp	%st, %st(1)
	fsubrp	%st, %st(1)
	fdivp	%st, %st(1)
	fdivrp	%st, %st(1)
	fsubp
	fdivrp
	fadd	%st(1), %st
	fadd	%st, %st(1)
	fsub	%st(1), %st
	fsub	%st, %st(1)
	fsubr	%st(2), %st
	fsubr	%st, %st(2)
	fdiv	%st(1), %st
	fdiv	%st, %st(1)
	fdivr	%st(1), %st
	fdivr	%st, %st(1)
	fmul	%st(1), %st
	fmul	%st, %st(3)
	fldz
	fld1
	fchs
	fabs
	fsqrt
	frndint
	fucompp
	fnstsw	%ax
	fldcw	(%rsp)
	fnstcw	2(%rsp)
	fcmovbe	%st(1), %st
	fwait
	ret
foo:	.long 0
