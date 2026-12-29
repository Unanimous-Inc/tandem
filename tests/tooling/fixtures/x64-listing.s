# One of every form the x86-64 integer encoder emits. `tandem asm --assemble`
# turns this into bytes and a listing, and the x64 group in tests/tooling.sh
# holds that listing against objdump on the same bytes.
mov %rax, %rbx
mov %al, %bl
movb %al, (%rbx)
mov %rax, 8(%rbx)
mov 8(%rax,%rbx,4), %rcx
mov (%rsp), %rax
mov -8(%rbp), %rax
mov 0x80(%rbp), %rax
mov %rax, -8(%r12)
mov 8(%r13), %r14
mov (%r12,%r13,8), %r15
movl $7, (%rax)
movb $255, (%rax)
movq $1, (%rax)
movq $1, %rax
movl $4294967295, %eax
movb $1, %al
movabs $0x123456789abcdef, %rax
movq $0x123456789, %rax
movzbl %al, %eax
movzbq %al, %rax
movzwl (%rax), %ecx
movswq (%rbx), %r12
movslq %eax, %rax
movsbl %dil, %r8d
lea 16(%rsp), %r12
lea 8(%rax,%rbx,2), %rdx
mov L3(%rip), %rax
lea L3(%rip), %rdx
add %rax, %rbx
addb $5, (%rax)
addq $300, %rax
subl $1, %eax
addq $0x1234, (%rax)
and %r12, %r13
or $255, %eax
xor %r8, %r9
cmp %rdx, %rsi
cmpb $0, (%rax)
test %rax, %rax
testl $15, %eax
imul %rbx, %rax
imul $7, %rbx, %rax
imul $300, (%rbx), %rax
mul %rcx
div %ecx
idiv %rcx
neg %rax
notl %eax
inc %rax
decq (%rbx)
shl $2, %rax
shr $1, %rdx
sar %cl, %rax
shlq $2, (%rax)
cltd
cqto
sete %al
setne %bl
setl %dil
setg %r11b
sete (%rax)
je L1
jne L2
jl L1
jge L2
jmp L1
L1:
call L2
push %rax
push %r12
pop %r12
push $5
push $300
leave
nop
ret
syscall
ud2
int3
L3:
nop
L2:
