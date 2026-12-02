#include <stdint.h>
#include <stdio.h>

#define ROR64(x,n) ((x>>n)|(x<<(64-n)))

static inline uint64_t load64_le(const uint8_t *b)
{
    uint64_t v=0;
    for(int i=0;i<8;i++)
    {
        v|=((uint64_t)b[i])<<(8*i);
    }
    return v;
}
static inline void store64_le(uint8_t *b, uint64_t v)
{
    for(int i=0;i<8;i++)
    {
        b[i]=(uint8_t)(v>>(i*8));
    }
}
static inline uint64_t pad_word(const uint8_t *in,size_t len)
{
    uint64_t v=0;
    for(int i=0;i<len;i++)
    {
        v|=((uint64_t)in[i])<<(i*8);
    }
    v|=((uint64_t)0x01)<<(8*len);
    return v;
}
static const uint64_t RC[16] = {
    0x000000000000003cULL, 0x000000000000002dULL,
    0x000000000000001eULL, 0x000000000000000fULL,
    0x00000000000000f0ULL, 0x00000000000000e1ULL,
    0x00000000000000d2ULL, 0x00000000000000c3ULL,
    0x00000000000000b4ULL, 0x00000000000000a5ULL,
    0x0000000000000096ULL, 0x0000000000000087ULL,
    0x0000000000000078ULL, 0x0000000000000069ULL,
    0x000000000000005aULL, 0x000000000000004bULL
};

static inline void ascon_pS(uint64_t S[5])
{
    S[0]^=S[4];
    S[4]^=S[3];
    S[2]^=S[1];

    uint64_t t0= ~S[0]&S[1];
    uint64_t t1= ~S[1]&S[2];
    uint64_t t2= ~S[2]&S[3];
    uint64_t t3= ~S[3]&S[4];
    uint64_t t4= ~S[4]&S[0];

    S[0]^=t1;
    S[1]^=t2;
    S[2]^=t3;
    S[3]^=t4;
    S[4]^=t0;

    S[1]^=S[0];
    S[0]^=S[4];
    S[3]^=S[2];
    S[2]= ~S[2];
}
static inline void ascon_pL(uint64_t S[5])
{
    S[0]^=ROR64(S[0],19)^ROR64(S[0],28);
    S[1]^=ROR64(S[1],61)^ROR64(S[1],39);
    S[2]^=ROR64(S[2],1) ^ROR64(S[2],6);
    S[3]^=ROR64(S[3],10)^ROR64(S[3],17);
    S[4]^=ROR64(S[4],7) ^ROR64(S[4],41);
}
static void ascon_p(uint64_t S[5],int rounds)
{
    for(int r=16-rounds;r<16;r++)
    {
        S[2]^=RC[r];
        ascon_pS(S);
        ascon_pL(S);
    printf("p%d round %2d: %016llx %016llx %016llx %016llx %016llx\n",
               rounds, r,
               (unsigned long long)S[0], (unsigned long long)S[1],
               (unsigned long long)S[2], (unsigned long long)S[3],
               (unsigned long long)S[4]);
    }
    printf("\n");
}
void ascon_aead128_encrypt(
    const uint8_t key[16],
    const uint8_t nonce[16],
    uint8_t tag[16],
    uint8_t *ct,
    const uint8_t *pt, size_t ptlen,
    const uint8_t *ad, size_t adlen
)
{
    uint64_t S[5];
    uint64_t K0=load64_le(key);
    uint64_t K1=load64_le(key+8);

    S[0]=0x00001000808c0001ULL;
    S[1]=K0;
    S[2]=K1;
    S[3]=load64_le(nonce);
    S[4]=load64_le(nonce+8);

    ascon_p(S,12);

    S[3]^=K0;
    S[4]^=K1;

    if(adlen>0)
    {
        while(adlen>=16)
        {
            S[0]^=load64_le(ad);
            S[1]^=load64_le(ad+8);
            ascon_p(S,8);
            ad=ad+16;
            adlen=adlen-16;
        }
        if(adlen<8)
        {
            S[0]^=pad_word(ad,adlen);
        }
        else
        {
            S[0]^=load64_le(ad);
            S[1]^=pad_word(ad+8,adlen-8);
        }
        ascon_p(S,8);
    }
    S[4]^=0x8000000000000000ULL;

    while(ptlen>=16)
    {
        S[0]^=load64_le(pt);
        S[1]^=load64_le(pt+8);
        store64_le(ct,S[0]);
        store64_le(ct+8,S[1]);

        ascon_p(S,8);

        pt+=16;
        ptlen-=16;
        ct+=16;
    }
    if(ptlen>=8)
    {
        store64_le(ct,S[0]^load64_le(pt));
        for(size_t i=0;i<ptlen-8;i++)
        {
            ct[8+i]=(uint8_t)(S[1]>>(8*i))^pt[8+i];
        }
        S[0]^=load64_le(pt);
        S[1]^=pad_word(pt+8,ptlen-8);
    }
    else
    {
        for(size_t i=0;i<ptlen;i++)
        {
            ct[i]=(uint8_t)(S[0]>>(i*8))^pt[i];
        }
        S[0]^=pad_word(pt,ptlen);
    }
    S[2]^=K0;
    S[3]^=K1;

    // DEBUG: dump state right before the final p12 permutation.
    // Compare this directly against the RTL's "[TIME ...] Pre-final s:" dump.
    printf("Pre-final S: %016llx %016llx %016llx %016llx %016llx\n",
           (unsigned long long)S[0], (unsigned long long)S[1],
           (unsigned long long)S[2], (unsigned long long)S[3],
           (unsigned long long)S[4]);

    ascon_p(S,12);

    uint64_t T0=S[3]^K0;
    uint64_t T1=S[4]^K1;

    store64_le(tag,T0);
    store64_le(tag+8,T1);
}

// Replace your main() with this:
int main(void) {
    uint8_t key[16] = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
    0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F
};

uint8_t nonce[16] = {
    0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
    0x18,0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F
};

uint8_t ad[8] = {
    0x30,0x31,0x32,0x33,
    0x34,0x35,0x36,0x37
};

uint8_t pt[16] = {
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,
    0x28,0x29,0x2A,0x2B,0x2C,0x2D,0x2E,0x2F
};

size_t adlen = 8;
size_t ptlen = 16;

    uint8_t ct[16];
    uint8_t tag[16];

    // --- Print Input Words for SystemVerilog Testbench ---
    printf("================ SYSTEMVERILOG TEST VECTORS ================\n");
    printf("key_0      = 64'h%016llx;\n", load64_le(key));
    printf("key_1      = 64'h%016llx;\n", load64_le(key + 8));
    printf("nonce_0    = 64'h%016llx;\n", load64_le(nonce));
    printf("nonce_1    = 64'h%016llx;\n", load64_le(nonce + 8));
    printf("AD Word 0  = 64'h%016llx;\n", load64_le(ad));
    printf("AD Word 1  = 64'h%016llx;\n", load64_le(ad + 8));

    printf("PT Word 0  = 64'h%016llx;\n", load64_le(pt));
    printf("PT Word 1  = 64'h%016llx;\n", load64_le(pt + 8));
    printf("============================================================\n\n");

    ascon_aead128_encrypt(key, nonce, tag, ct, pt, ptlen, ad, adlen);

    // --- Format Outputs to Match EDA Playground Log ---
    uint64_t ct_w0 = load64_le(ct);
    uint64_t ct_w1 = load64_le(ct + 8);
    uint64_t tag_w0 = load64_le(tag);
    uint64_t tag_w1 = load64_le(tag + 8);

    printf("================ EXPECTED HARDWARE OUTPUTS ================\n");
    printf("Ciphertext Word 0: 0x%016llx\n", ct_w0);
    printf("Ciphertext Word 1: 0x%016llx\n", ct_w1);
    printf("Final Tag (128b) : 0x%016llx%016llx\n", tag_w0, tag_w1);
    printf("============================================================\n");

    return 0;
}
