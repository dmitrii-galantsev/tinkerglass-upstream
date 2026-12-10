// SPDX-License-Identifier: AGPL-3.0-or-later
#define POS(a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p) a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p,-p,-o,-n,-m,-l,-k,-j,-i,-h,-g,-f,-e,-d,-c,-b,-a,
#define NEG(a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p) 128-a,128-b,128-c,128-d,128-e,128-f,128-g,128-h,128-i,128-j,128-k,128-l,128-m,128-n,128-o,128-p,128+p,128+o,128+n,128+m,128+l,128+k,128+j,128+i,128+h,128+g,128+f,128+e,128+d,128+c,128+b,128+a,
#define R0(F) F(32,51,56,58,59,60,61,61,62,62,62,62,62,62,63,63)
#define R1(F) F(13,32,42,48,51,53,55,56,57,58,58,59,59,59,60,60)
#define R2(F) F(8,22,32,39,43,47,49,51,52,54,54,55,56,57,57,57)
#define R3(F) F(6,16,25,32,37,41,44,46,48,50,51,52,53,54,54,55)
#define R4(F) F(5,13,21,27,32,36,39,42,44,46,48,49,50,51,52,52)
#define R5(F) F(4,11,17,23,28,32,35,38,41,43,44,46,47,48,49,50)
#define R6(F) F(3,9,15,20,25,29,32,35,37,40,41,43,44,46,47,48)
#define R7(F) F(3,8,13,18,22,26,29,32,35,37,39,40,42,43,45,46)
#define R8(F) F(2,7,12,16,20,23,27,29,32,34,36,38,40,41,42,44)
#define R9(F) F(2,6,10,14,18,21,24,27,30,32,34,36,38,39,40,42)
#define R10(F) F(2,6,10,13,16,20,23,25,28,30,32,34,36,37,38,40)
#define R11(F) F(2,5,9,12,15,18,21,24,26,28,30,32,34,35,37,38)
#define R12(F) F(2,5,8,11,14,17,20,22,24,26,28,30,32,34,35,36)
#define R13(F) F(2,5,7,10,13,16,18,21,23,25,27,29,30,32,33,35)
#define R14(F) F(1,4,7,10,12,15,17,19,22,24,26,27,29,31,32,33)
#define R15(F) F(1,4,7,9,12,14,16,18,20,22,24,26,28,29,31,32)
static const uint8_t pair_lut[1024] = {
    R0(POS) R1(POS) R2(POS) R3(POS) R4(POS) R5(POS) R6(POS) R7(POS)
    R8(POS) R9(POS) R10(POS) R11(POS) R12(POS) R13(POS) R14(POS) R15(POS)
    R15(NEG) R14(NEG) R13(NEG) R12(NEG) R11(NEG) R10(NEG) R9(NEG) R8(NEG)
    R7(NEG) R6(NEG) R5(NEG) R4(NEG) R3(NEG) R2(NEG) R1(NEG) R0(NEG)
};
#undef POS
#undef NEG
#undef R0
#undef R1
#undef R2
#undef R3
#undef R4
#undef R5
#undef R6
#undef R7
#undef R8
#undef R9
#undef R10
#undef R11
#undef R12
#undef R13
#undef R14
#undef R15
