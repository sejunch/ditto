	.text
f:
	cmpeqss %xmm1, %xmm0
	cmpltsd %xmm2, %xmm3
	cmplesd (%rax), %xmm9
	cmpunordps %xmm4, %xmm5
	cmpneqpd 16(%rsp), %xmm6
	cmpnltss %xmm7, %xmm8
	cmpnlesd %xmm1, %xmm2
	cmpordpd %xmm3, %xmm4
	cmpsd $5, %xmm1, %xmm2
	cmpps $2, (%rdi), %xmm15
	cmpsb
	cmpsl
	ret
