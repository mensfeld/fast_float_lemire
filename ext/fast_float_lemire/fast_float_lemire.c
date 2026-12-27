/*
 * Eisel-Lemire algorithm for fast string-to-double conversion
 *
 * Based on the algorithm by Daniel Lemire and Michael Eisel
 * Reference: "Number Parsing at a Gigabyte per Second" (Software: Practice and Experience, 2021)
 * https://arxiv.org/abs/2101.11408
 *
 * This implementation is based on:
 * - Go standard library (strconv/eisel_lemire.go)
 * - fast_float C++ library (https://github.com/fastfloat/fast_float)
 *
 * Educational Note:
 * This algorithm is ~2.6x faster than strtod for numbers with many significant
 * digits (like Pi with 16 digits), but ~9% SLOWER for simple numbers like "1.5".
 * Since most Ruby applications deal with simple numbers, this optimization was
 * NOT submitted to Ruby core.
 */

#include <ruby.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

/* ============================================================================
 * Constants
 * ============================================================================ */

#define FASTFLOAT_SMALLEST_POWER -342
#define FASTFLOAT_LARGEST_POWER 308

#define DOUBLE_MANTISSA_BITS 52
#define DOUBLE_EXPONENT_BIAS 1023

/* Maximum mantissa value that fits exactly in a double (2^53) */
#define MAX_EXACT_MANTISSA 9007199254740992ULL

/* Maximum exponent for exact power-of-10 representation in double */
#define MAX_EXACT_POW10 22

/*
 * Exact powers of 10 for fast path.
 * 10^0 through 10^22 are exactly representable in IEEE 754 double.
 */
static const double EXACT_POWERS_OF_10[] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,
    1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19,
    1e20, 1e21, 1e22
};

/* ============================================================================
 * 128-bit multiplication helpers
 * ============================================================================ */

#if defined(__SIZEOF_INT128__) && !defined(FAST_FLOAT_NO_INT128)
typedef __uint128_t ff_uint128_t;

static inline uint64_t
mul128_upper64(uint64_t a, uint64_t b)
{
    ff_uint128_t product = (ff_uint128_t)a * (ff_uint128_t)b;
    return (uint64_t)(product >> 64);
}

static inline void
mul128(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
    ff_uint128_t product = (ff_uint128_t)a * (ff_uint128_t)b;
    *hi = (uint64_t)(product >> 64);
    *lo = (uint64_t)product;
}

#else
/* Portable 64-bit multiplication */
static inline void
mul128(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
    uint64_t a_lo = (uint32_t)a;
    uint64_t a_hi = a >> 32;
    uint64_t b_lo = (uint32_t)b;
    uint64_t b_hi = b >> 32;

    uint64_t p0 = a_lo * b_lo;
    uint64_t p1 = a_lo * b_hi;
    uint64_t p2 = a_hi * b_lo;
    uint64_t p3 = a_hi * b_hi;

    uint64_t middle = p1 + (p0 >> 32) + (uint32_t)p2;
    *hi = p3 + (middle >> 32) + (p2 >> 32);
    *lo = (middle << 32) | (uint32_t)p0;
}

static inline uint64_t
mul128_upper64(uint64_t a, uint64_t b)
{
    uint64_t hi, lo;
    mul128(a, b, &hi, &lo);
    return hi;
}
#endif

/* Count leading zeros */
static inline int
clz64(uint64_t x)
{
#if defined(__GNUC__) || defined(__clang__)
    return x ? __builtin_clzll(x) : 64;
#else
    int n = 0;
    if (x == 0) return 64;
    if ((x & 0xFFFFFFFF00000000ULL) == 0) { n += 32; x <<= 32; }
    if ((x & 0xFFFF000000000000ULL) == 0) { n += 16; x <<= 16; }
    if ((x & 0xFF00000000000000ULL) == 0) { n += 8; x <<= 8; }
    if ((x & 0xF000000000000000ULL) == 0) { n += 4; x <<= 4; }
    if ((x & 0xC000000000000000ULL) == 0) { n += 2; x <<= 2; }
    if ((x & 0x8000000000000000ULL) == 0) { n += 1; }
    return n;
#endif
}

/* ============================================================================
 * Powers of 5 lookup table
 * ============================================================================ */

/*
 * Table of 5^q for q in [-342, 308], stored as 128-bit values.
 * Each entry is the 128 most significant bits of 5^q * 2^k for appropriate k.
 * As in fast_float, the entries for q in [-27, -1] are rounded up: the product
 * for an exact tie then never lands just below the tie.
 */
static const uint64_t POWERS_OF_FIVE_128[][2] = {
    /* 5^-342 */ {0xeef453d6923bd65aULL, 0x113faa2906a13b3fULL},
    /* 5^-341 */ {0x9558b4661b6565f8ULL, 0x4ac7ca59a424c507ULL},
    /* 5^-340 */ {0xbaaee17fa23ebf76ULL, 0x5d79bcf00d2df649ULL},
    /* 5^-339 */ {0xe95a99df8ace6f53ULL, 0xf4d82c2c107973dcULL},
    /* 5^-338 */ {0x91d8a02bb6c10594ULL, 0x79071b9b8a4be869ULL},
    /* 5^-337 */ {0xb64ec836a47146f9ULL, 0x9748e2826cdee284ULL},
    /* 5^-336 */ {0xe3e27a444d8d98b7ULL, 0xfd1b1b2308169b25ULL},
    /* 5^-335 */ {0x8e6d8c6ab0787f72ULL, 0xfe30f0f5e50e20f7ULL},
    /* 5^-334 */ {0xb208ef855c969f4fULL, 0xbdbd2d335e51a935ULL},
    /* 5^-333 */ {0xde8b2b66b3bc4723ULL, 0xad2c788035e61382ULL},
    /* 5^-332 */ {0x8b16fb203055ac76ULL, 0x4c3bcb5021afcc31ULL},
    /* 5^-331 */ {0xaddcb9e83c6b1793ULL, 0xdf4abe242a1bbf3dULL},
    /* 5^-330 */ {0xd953e8624b85dd78ULL, 0xd71d6dad34a2af0dULL},
    /* 5^-329 */ {0x87d4713d6f33aa6bULL, 0x8672648c40e5ad68ULL},
    /* 5^-328 */ {0xa9c98d8ccb009506ULL, 0x680efdaf511f18c2ULL},
    /* 5^-327 */ {0xd43bf0effdc0ba48ULL, 0x0212bd1b2566def2ULL},
    /* 5^-326 */ {0x84a57695fe98746dULL, 0x014bb630f7604b57ULL},
    /* 5^-325 */ {0xa5ced43b7e3e9188ULL, 0x419ea3bd35385e2dULL},
    /* 5^-324 */ {0xcf42894a5dce35eaULL, 0x52064cac828675b9ULL},
    /* 5^-323 */ {0x818995ce7aa0e1b2ULL, 0x7343efebd1940993ULL},
    /* 5^-322 */ {0xa1ebfb4219491a1fULL, 0x1014ebe6c5f90bf8ULL},
    /* 5^-321 */ {0xca66fa129f9b60a6ULL, 0xd41a26e077774ef6ULL},
    /* 5^-320 */ {0xfd00b897478238d0ULL, 0x8920b098955522b4ULL},
    /* 5^-319 */ {0x9e20735e8cb16382ULL, 0x55b46e5f5d5535b0ULL},
    /* 5^-318 */ {0xc5a890362fddbc62ULL, 0xeb2189f734aa831dULL},
    /* 5^-317 */ {0xf712b443bbd52b7bULL, 0xa5e9ec7501d523e4ULL},
    /* 5^-316 */ {0x9a6bb0aa55653b2dULL, 0x47b233c92125366eULL},
    /* 5^-315 */ {0xc1069cd4eabe89f8ULL, 0x999ec0bb696e840aULL},
    /* 5^-314 */ {0xf148440a256e2c76ULL, 0xc00670ea43ca250dULL},
    /* 5^-313 */ {0x96cd2a865764dbcaULL, 0x380406926a5e5728ULL},
    /* 5^-312 */ {0xbc807527ed3e12bcULL, 0xc605083704f5ecf2ULL},
    /* 5^-311 */ {0xeba09271e88d976bULL, 0xf7864a44c633682eULL},
    /* 5^-310 */ {0x93445b8731587ea3ULL, 0x7ab3ee6afbe0211dULL},
    /* 5^-309 */ {0xb8157268fdae9e4cULL, 0x5960ea05bad82964ULL},
    /* 5^-308 */ {0xe61acf033d1a45dfULL, 0x6fb92487298e33bdULL},
    /* 5^-307 */ {0x8fd0c16206306babULL, 0xa5d3b6d479f8e056ULL},
    /* 5^-306 */ {0xb3c4f1ba87bc8696ULL, 0x8f48a4899877186cULL},
    /* 5^-305 */ {0xe0b62e2929aba83cULL, 0x331acdabfe94de87ULL},
    /* 5^-304 */ {0x8c71dcd9ba0b4925ULL, 0x9ff0c08b7f1d0b14ULL},
    /* 5^-303 */ {0xaf8e5410288e1b6fULL, 0x07ecf0ae5ee44dd9ULL},
    /* 5^-302 */ {0xdb71e91432b1a24aULL, 0xc9e82cd9f69d6150ULL},
    /* 5^-301 */ {0x892731ac9faf056eULL, 0xbe311c083a225cd2ULL},
    /* 5^-300 */ {0xab70fe17c79ac6caULL, 0x6dbd630a48aaf406ULL},
    /* 5^-299 */ {0xd64d3d9db981787dULL, 0x092cbbccdad5b108ULL},
    /* 5^-298 */ {0x85f0468293f0eb4eULL, 0x25bbf56008c58ea5ULL},
    /* 5^-297 */ {0xa76c582338ed2621ULL, 0xaf2af2b80af6f24eULL},
    /* 5^-296 */ {0xd1476e2c07286faaULL, 0x1af5af660db4aee1ULL},
    /* 5^-295 */ {0x82cca4db847945caULL, 0x50d98d9fc890ed4dULL},
    /* 5^-294 */ {0xa37fce126597973cULL, 0xe50ff107bab528a0ULL},
    /* 5^-293 */ {0xcc5fc196fefd7d0cULL, 0x1e53ed49a96272c8ULL},
    /* 5^-292 */ {0xff77b1fcbebcdc4fULL, 0x25e8e89c13bb0f7aULL},
    /* 5^-291 */ {0x9faacf3df73609b1ULL, 0x77b191618c54e9acULL},
    /* 5^-290 */ {0xc795830d75038c1dULL, 0xd59df5b9ef6a2417ULL},
    /* 5^-289 */ {0xf97ae3d0d2446f25ULL, 0x4b0573286b44ad1dULL},
    /* 5^-288 */ {0x9becce62836ac577ULL, 0x4ee367f9430aec32ULL},
    /* 5^-287 */ {0xc2e801fb244576d5ULL, 0x229c41f793cda73fULL},
    /* 5^-286 */ {0xf3a20279ed56d48aULL, 0x6b43527578c1110fULL},
    /* 5^-285 */ {0x9845418c345644d6ULL, 0x830a13896b78aaa9ULL},
    /* 5^-284 */ {0xbe5691ef416bd60cULL, 0x23cc986bc656d553ULL},
    /* 5^-283 */ {0xedec366b11c6cb8fULL, 0x2cbfbe86b7ec8aa8ULL},
    /* 5^-282 */ {0x94b3a202eb1c3f39ULL, 0x7bf7d71432f3d6a9ULL},
    /* 5^-281 */ {0xb9e08a83a5e34f07ULL, 0xdaf5ccd93fb0cc53ULL},
    /* 5^-280 */ {0xe858ad248f5c22c9ULL, 0xd1b3400f8f9cff68ULL},
    /* 5^-279 */ {0x91376c36d99995beULL, 0x23100809b9c21fa1ULL},
    /* 5^-278 */ {0xb58547448ffffb2dULL, 0xabd40a0c2832a78aULL},
    /* 5^-277 */ {0xe2e69915b3fff9f9ULL, 0x16c90c8f323f516cULL},
    /* 5^-276 */ {0x8dd01fad907ffc3bULL, 0xae3da7d97f6792e3ULL},
    /* 5^-275 */ {0xb1442798f49ffb4aULL, 0x99cd11cfdf41779cULL},
    /* 5^-274 */ {0xdd95317f31c7fa1dULL, 0x40405643d711d583ULL},
    /* 5^-273 */ {0x8a7d3eef7f1cfc52ULL, 0x482835ea666b2572ULL},
    /* 5^-272 */ {0xad1c8eab5ee43b66ULL, 0xda3243650005eecfULL},
    /* 5^-271 */ {0xd863b256369d4a40ULL, 0x90bed43e40076a82ULL},
    /* 5^-270 */ {0x873e4f75e2224e68ULL, 0x5a7744a6e804a291ULL},
    /* 5^-269 */ {0xa90de3535aaae202ULL, 0x711515d0a205cb36ULL},
    /* 5^-268 */ {0xd3515c2831559a83ULL, 0x0d5a5b44ca873e03ULL},
    /* 5^-267 */ {0x8412d9991ed58091ULL, 0xe858790afe9486c2ULL},
    /* 5^-266 */ {0xa5178fff668ae0b6ULL, 0x626e974dbe39a872ULL},
    /* 5^-265 */ {0xce5d73ff402d98e3ULL, 0xfb0a3d212dc8128fULL},
    /* 5^-264 */ {0x80fa687f881c7f8eULL, 0x7ce66634bc9d0b99ULL},
    /* 5^-263 */ {0xa139029f6a239f72ULL, 0x1c1fffc1ebc44e80ULL},
    /* 5^-262 */ {0xc987434744ac874eULL, 0xa327ffb266b56220ULL},
    /* 5^-261 */ {0xfbe9141915d7a922ULL, 0x4bf1ff9f0062baa8ULL},
    /* 5^-260 */ {0x9d71ac8fada6c9b5ULL, 0x6f773fc3603db4a9ULL},
    /* 5^-259 */ {0xc4ce17b399107c22ULL, 0xcb550fb4384d21d3ULL},
    /* 5^-258 */ {0xf6019da07f549b2bULL, 0x7e2a53a146606a48ULL},
    /* 5^-257 */ {0x99c102844f94e0fbULL, 0x2eda7444cbfc426dULL},
    /* 5^-256 */ {0xc0314325637a1939ULL, 0xfa911155fefb5308ULL},
    /* 5^-255 */ {0xf03d93eebc589f88ULL, 0x793555ab7eba27caULL},
    /* 5^-254 */ {0x96267c7535b763b5ULL, 0x4bc1558b2f3458deULL},
    /* 5^-253 */ {0xbbb01b9283253ca2ULL, 0x9eb1aaedfb016f16ULL},
    /* 5^-252 */ {0xea9c227723ee8bcbULL, 0x465e15a979c1cadcULL},
    /* 5^-251 */ {0x92a1958a7675175fULL, 0x0bfacd89ec191ec9ULL},
    /* 5^-250 */ {0xb749faed14125d36ULL, 0xcef980ec671f667bULL},
    /* 5^-249 */ {0xe51c79a85916f484ULL, 0x82b7e12780e7401aULL},
    /* 5^-248 */ {0x8f31cc0937ae58d2ULL, 0xd1b2ecb8b0908810ULL},
    /* 5^-247 */ {0xb2fe3f0b8599ef07ULL, 0x861fa7e6dcb4aa15ULL},
    /* 5^-246 */ {0xdfbdcece67006ac9ULL, 0x67a791e093e1d49aULL},
    /* 5^-245 */ {0x8bd6a141006042bdULL, 0xe0c8bb2c5c6d24e0ULL},
    /* 5^-244 */ {0xaecc49914078536dULL, 0x58fae9f773886e18ULL},
    /* 5^-243 */ {0xda7f5bf590966848ULL, 0xaf39a475506a899eULL},
    /* 5^-242 */ {0x888f99797a5e012dULL, 0x6d8406c952429603ULL},
    /* 5^-241 */ {0xaab37fd7d8f58178ULL, 0xc8e5087ba6d33b83ULL},
    /* 5^-240 */ {0xd5605fcdcf32e1d6ULL, 0xfb1e4a9a90880a64ULL},
    /* 5^-239 */ {0x855c3be0a17fcd26ULL, 0x5cf2eea09a55067fULL},
    /* 5^-238 */ {0xa6b34ad8c9dfc06fULL, 0xf42faa48c0ea481eULL},
    /* 5^-237 */ {0xd0601d8efc57b08bULL, 0xf13b94daf124da26ULL},
    /* 5^-236 */ {0x823c12795db6ce57ULL, 0x76c53d08d6b70858ULL},
    /* 5^-235 */ {0xa2cb1717b52481edULL, 0x54768c4b0c64ca6eULL},
    /* 5^-234 */ {0xcb7ddcdda26da268ULL, 0xa9942f5dcf7dfd09ULL},
    /* 5^-233 */ {0xfe5d54150b090b02ULL, 0xd3f93b35435d7c4cULL},
    /* 5^-232 */ {0x9efa548d26e5a6e1ULL, 0xc47bc5014a1a6dafULL},
    /* 5^-231 */ {0xc6b8e9b0709f109aULL, 0x359ab6419ca1091bULL},
    /* 5^-230 */ {0xf867241c8cc6d4c0ULL, 0xc30163d203c94b62ULL},
    /* 5^-229 */ {0x9b407691d7fc44f8ULL, 0x79e0de63425dcf1dULL},
    /* 5^-228 */ {0xc21094364dfb5636ULL, 0x985915fc12f542e4ULL},
    /* 5^-227 */ {0xf294b943e17a2bc4ULL, 0x3e6f5b7b17b2939dULL},
    /* 5^-226 */ {0x979cf3ca6cec5b5aULL, 0xa705992ceecf9c42ULL},
    /* 5^-225 */ {0xbd8430bd08277231ULL, 0x50c6ff782a838353ULL},
    /* 5^-224 */ {0xece53cec4a314ebdULL, 0xa4f8bf5635246428ULL},
    /* 5^-223 */ {0x940f4613ae5ed136ULL, 0x871b7795e136be99ULL},
    /* 5^-222 */ {0xb913179899f68584ULL, 0x28e2557b59846e3fULL},
    /* 5^-221 */ {0xe757dd7ec07426e5ULL, 0x331aeada2fe589cfULL},
    /* 5^-220 */ {0x9096ea6f3848984fULL, 0x3ff0d2c85def7621ULL},
    /* 5^-219 */ {0xb4bca50b065abe63ULL, 0x0fed077a756b53a9ULL},
    /* 5^-218 */ {0xe1ebce4dc7f16dfbULL, 0xd3e8495912c62894ULL},
    /* 5^-217 */ {0x8d3360f09cf6e4bdULL, 0x64712dd7abbbd95cULL},
    /* 5^-216 */ {0xb080392cc4349decULL, 0xbd8d794d96aacfb3ULL},
    /* 5^-215 */ {0xdca04777f541c567ULL, 0xecf0d7a0fc5583a0ULL},
    /* 5^-214 */ {0x89e42caaf9491b60ULL, 0xf41686c49db57244ULL},
    /* 5^-213 */ {0xac5d37d5b79b6239ULL, 0x311c2875c522ced5ULL},
    /* 5^-212 */ {0xd77485cb25823ac7ULL, 0x7d633293366b828bULL},
    /* 5^-211 */ {0x86a8d39ef77164bcULL, 0xae5dff9c02033197ULL},
    /* 5^-210 */ {0xa8530886b54dbdebULL, 0xd9f57f830283fdfdULL},
    /* 5^-209 */ {0xd267caa862a12d66ULL, 0xd072df63c324fd7bULL},
    /* 5^-208 */ {0x8380dea93da4bc60ULL, 0x4247cb9e59f71e6dULL},
    /* 5^-207 */ {0xa46116538d0deb78ULL, 0x52d9be85f074e608ULL},
    /* 5^-206 */ {0xcd795be870516656ULL, 0x67902e276c921f8bULL},
    /* 5^-205 */ {0x806bd9714632dff6ULL, 0x00ba1cd8a3db53b6ULL},
    /* 5^-204 */ {0xa086cfcd97bf97f3ULL, 0x80e8a40eccd228a4ULL},
    /* 5^-203 */ {0xc8a883c0fdaf7df0ULL, 0x6122cd128006b2cdULL},
    /* 5^-202 */ {0xfad2a4b13d1b5d6cULL, 0x796b805720085f81ULL},
    /* 5^-201 */ {0x9cc3a6eec6311a63ULL, 0xcbe3303674053bb0ULL},
    /* 5^-200 */ {0xc3f490aa77bd60fcULL, 0xbedbfc4411068a9cULL},
    /* 5^-199 */ {0xf4f1b4d515acb93bULL, 0xee92fb5515482d44ULL},
    /* 5^-198 */ {0x991711052d8bf3c5ULL, 0x751bdd152d4d1c4aULL},
    /* 5^-197 */ {0xbf5cd54678eef0b6ULL, 0xd262d45a78a0635dULL},
    /* 5^-196 */ {0xef340a98172aace4ULL, 0x86fb897116c87c34ULL},
    /* 5^-195 */ {0x9580869f0e7aac0eULL, 0xd45d35e6ae3d4da0ULL},
    /* 5^-194 */ {0xbae0a846d2195712ULL, 0x8974836059cca109ULL},
    /* 5^-193 */ {0xe998d258869facd7ULL, 0x2bd1a438703fc94bULL},
    /* 5^-192 */ {0x91ff83775423cc06ULL, 0x7b6306a34627ddcfULL},
    /* 5^-191 */ {0xb67f6455292cbf08ULL, 0x1a3bc84c17b1d542ULL},
    /* 5^-190 */ {0xe41f3d6a7377eecaULL, 0x20caba5f1d9e4a93ULL},
    /* 5^-189 */ {0x8e938662882af53eULL, 0x547eb47b7282ee9cULL},
    /* 5^-188 */ {0xb23867fb2a35b28dULL, 0xe99e619a4f23aa43ULL},
    /* 5^-187 */ {0xdec681f9f4c31f31ULL, 0x6405fa00e2ec94d4ULL},
    /* 5^-186 */ {0x8b3c113c38f9f37eULL, 0xde83bc408dd3dd04ULL},
    /* 5^-185 */ {0xae0b158b4738705eULL, 0x9624ab50b148d445ULL},
    /* 5^-184 */ {0xd98ddaee19068c76ULL, 0x3badd624dd9b0957ULL},
    /* 5^-183 */ {0x87f8a8d4cfa417c9ULL, 0xe54ca5d70a80e5d6ULL},
    /* 5^-182 */ {0xa9f6d30a038d1dbcULL, 0x5e9fcf4ccd211f4cULL},
    /* 5^-181 */ {0xd47487cc8470652bULL, 0x7647c3200069671fULL},
    /* 5^-180 */ {0x84c8d4dfd2c63f3bULL, 0x29ecd9f40041e073ULL},
    /* 5^-179 */ {0xa5fb0a17c777cf09ULL, 0xf468107100525890ULL},
    /* 5^-178 */ {0xcf79cc9db955c2ccULL, 0x7182148d4066eeb4ULL},
    /* 5^-177 */ {0x81ac1fe293d599bfULL, 0xc6f14cd848405530ULL},
    /* 5^-176 */ {0xa21727db38cb002fULL, 0xb8ada00e5a506a7cULL},
    /* 5^-175 */ {0xca9cf1d206fdc03bULL, 0xa6d90811f0e4851cULL},
    /* 5^-174 */ {0xfd442e4688bd304aULL, 0x908f4a166d1da663ULL},
    /* 5^-173 */ {0x9e4a9cec15763e2eULL, 0x9a598e4e043287feULL},
    /* 5^-172 */ {0xc5dd44271ad3cdbaULL, 0x40eff1e1853f29fdULL},
    /* 5^-171 */ {0xf7549530e188c128ULL, 0xd12bee59e68ef47cULL},
    /* 5^-170 */ {0x9a94dd3e8cf578b9ULL, 0x82bb74f8301958ceULL},
    /* 5^-169 */ {0xc13a148e3032d6e7ULL, 0xe36a52363c1faf01ULL},
    /* 5^-168 */ {0xf18899b1bc3f8ca1ULL, 0xdc44e6c3cb279ac1ULL},
    /* 5^-167 */ {0x96f5600f15a7b7e5ULL, 0x29ab103a5ef8c0b9ULL},
    /* 5^-166 */ {0xbcb2b812db11a5deULL, 0x7415d448f6b6f0e7ULL},
    /* 5^-165 */ {0xebdf661791d60f56ULL, 0x111b495b3464ad21ULL},
    /* 5^-164 */ {0x936b9fcebb25c995ULL, 0xcab10dd900beec34ULL},
    /* 5^-163 */ {0xb84687c269ef3bfbULL, 0x3d5d514f40eea742ULL},
    /* 5^-162 */ {0xe65829b3046b0afaULL, 0x0cb4a5a3112a5112ULL},
    /* 5^-161 */ {0x8ff71a0fe2c2e6dcULL, 0x47f0e785eaba72abULL},
    /* 5^-160 */ {0xb3f4e093db73a093ULL, 0x59ed216765690f56ULL},
    /* 5^-159 */ {0xe0f218b8d25088b8ULL, 0x306869c13ec3532cULL},
    /* 5^-158 */ {0x8c974f7383725573ULL, 0x1e414218c73a13fbULL},
    /* 5^-157 */ {0xafbd2350644eeacfULL, 0xe5d1929ef90898faULL},
    /* 5^-156 */ {0xdbac6c247d62a583ULL, 0xdf45f746b74abf39ULL},
    /* 5^-155 */ {0x894bc396ce5da772ULL, 0x6b8bba8c328eb783ULL},
    /* 5^-154 */ {0xab9eb47c81f5114fULL, 0x066ea92f3f326564ULL},
    /* 5^-153 */ {0xd686619ba27255a2ULL, 0xc80a537b0efefebdULL},
    /* 5^-152 */ {0x8613fd0145877585ULL, 0xbd06742ce95f5f36ULL},
    /* 5^-151 */ {0xa798fc4196e952e7ULL, 0x2c48113823b73704ULL},
    /* 5^-150 */ {0xd17f3b51fca3a7a0ULL, 0xf75a15862ca504c5ULL},
    /* 5^-149 */ {0x82ef85133de648c4ULL, 0x9a984d73dbe722fbULL},
    /* 5^-148 */ {0xa3ab66580d5fdaf5ULL, 0xc13e60d0d2e0ebbaULL},
    /* 5^-147 */ {0xcc963fee10b7d1b3ULL, 0x318df905079926a8ULL},
    /* 5^-146 */ {0xffbbcfe994e5c61fULL, 0xfdf17746497f7052ULL},
    /* 5^-145 */ {0x9fd561f1fd0f9bd3ULL, 0xfeb6ea8bedefa633ULL},
    /* 5^-144 */ {0xc7caba6e7c5382c8ULL, 0xfe64a52ee96b8fc0ULL},
    /* 5^-143 */ {0xf9bd690a1b68637bULL, 0x3dfdce7aa3c673b0ULL},
    /* 5^-142 */ {0x9c1661a651213e2dULL, 0x06bea10ca65c084eULL},
    /* 5^-141 */ {0xc31bfa0fe5698db8ULL, 0x486e494fcff30a62ULL},
    /* 5^-140 */ {0xf3e2f893dec3f126ULL, 0x5a89dba3c3efccfaULL},
    /* 5^-139 */ {0x986ddb5c6b3a76b7ULL, 0xf89629465a75e01cULL},
    /* 5^-138 */ {0xbe89523386091465ULL, 0xf6bbb397f1135823ULL},
    /* 5^-137 */ {0xee2ba6c0678b597fULL, 0x746aa07ded582e2cULL},
    /* 5^-136 */ {0x94db483840b717efULL, 0xa8c2a44eb4571cdcULL},
    /* 5^-135 */ {0xba121a4650e4ddebULL, 0x92f34d62616ce413ULL},
    /* 5^-134 */ {0xe896a0d7e51e1566ULL, 0x77b020baf9c81d17ULL},
    /* 5^-133 */ {0x915e2486ef32cd60ULL, 0x0ace1474dc1d122eULL},
    /* 5^-132 */ {0xb5b5ada8aaff80b8ULL, 0x0d819992132456baULL},
    /* 5^-131 */ {0xe3231912d5bf60e6ULL, 0x10e1fff697ed6c69ULL},
    /* 5^-130 */ {0x8df5efabc5979c8fULL, 0xca8d3ffa1ef463c1ULL},
    /* 5^-129 */ {0xb1736b96b6fd83b3ULL, 0xbd308ff8a6b17cb2ULL},
    /* 5^-128 */ {0xddd0467c64bce4a0ULL, 0xac7cb3f6d05ddbdeULL},
    /* 5^-127 */ {0x8aa22c0dbef60ee4ULL, 0x6bcdf07a423aa96bULL},
    /* 5^-126 */ {0xad4ab7112eb3929dULL, 0x86c16c98d2c953c6ULL},
    /* 5^-125 */ {0xd89d64d57a607744ULL, 0xe871c7bf077ba8b7ULL},
    /* 5^-124 */ {0x87625f056c7c4a8bULL, 0x11471cd764ad4972ULL},
    /* 5^-123 */ {0xa93af6c6c79b5d2dULL, 0xd598e40d3dd89bcfULL},
    /* 5^-122 */ {0xd389b47879823479ULL, 0x4aff1d108d4ec2c3ULL},
    /* 5^-121 */ {0x843610cb4bf160cbULL, 0xcedf722a585139baULL},
    /* 5^-120 */ {0xa54394fe1eedb8feULL, 0xc2974eb4ee658828ULL},
    /* 5^-119 */ {0xce947a3da6a9273eULL, 0x733d226229feea32ULL},
    /* 5^-118 */ {0x811ccc668829b887ULL, 0x0806357d5a3f525fULL},
    /* 5^-117 */ {0xa163ff802a3426a8ULL, 0xca07c2dcb0cf26f7ULL},
    /* 5^-116 */ {0xc9bcff6034c13052ULL, 0xfc89b393dd02f0b5ULL},
    /* 5^-115 */ {0xfc2c3f3841f17c67ULL, 0xbbac2078d443ace2ULL},
    /* 5^-114 */ {0x9d9ba7832936edc0ULL, 0xd54b944b84aa4c0dULL},
    /* 5^-113 */ {0xc5029163f384a931ULL, 0x0a9e795e65d4df11ULL},
    /* 5^-112 */ {0xf64335bcf065d37dULL, 0x4d4617b5ff4a16d5ULL},
    /* 5^-111 */ {0x99ea0196163fa42eULL, 0x504bced1bf8e4e45ULL},
    /* 5^-110 */ {0xc06481fb9bcf8d39ULL, 0xe45ec2862f71e1d6ULL},
    /* 5^-109 */ {0xf07da27a82c37088ULL, 0x5d767327bb4e5a4cULL},
    /* 5^-108 */ {0x964e858c91ba2655ULL, 0x3a6a07f8d510f86fULL},
    /* 5^-107 */ {0xbbe226efb628afeaULL, 0x890489f70a55368bULL},
    /* 5^-106 */ {0xeadab0aba3b2dbe5ULL, 0x2b45ac74ccea842eULL},
    /* 5^-105 */ {0x92c8ae6b464fc96fULL, 0x3b0b8bc90012929dULL},
    /* 5^-104 */ {0xb77ada0617e3bbcbULL, 0x09ce6ebb40173744ULL},
    /* 5^-103 */ {0xe55990879ddcaabdULL, 0xcc420a6a101d0515ULL},
    /* 5^-102 */ {0x8f57fa54c2a9eab6ULL, 0x9fa946824a12232dULL},
    /* 5^-101 */ {0xb32df8e9f3546564ULL, 0x47939822dc96abf9ULL},
    /* 5^-100 */ {0xdff9772470297ebdULL, 0x59787e2b93bc56f7ULL},
    /* 5^-99 */  {0x8bfbea76c619ef36ULL, 0x57eb4edb3c55b65aULL},
    /* 5^-98 */  {0xaefae51477a06b03ULL, 0xede622920b6b23f1ULL},
    /* 5^-97 */  {0xdab99e59958885c4ULL, 0xe95fab368e45ecedULL},
    /* 5^-96 */  {0x88b402f7fd75539bULL, 0x11dbcb0218ebb414ULL},
    /* 5^-95 */  {0xaae103b5fcd2a881ULL, 0xd652bdc29f26a119ULL},
    /* 5^-94 */  {0xd59944a37c0752a2ULL, 0x4be76d3346f0495fULL},
    /* 5^-93 */  {0x857fcae62d8493a5ULL, 0x6f70a4400c562ddbULL},
    /* 5^-92 */  {0xa6dfbd9fb8e5b88eULL, 0xcb4ccd500f6bb952ULL},
    /* 5^-91 */  {0xd097ad07a71f26b2ULL, 0x7e2000a41346a7a7ULL},
    /* 5^-90 */  {0x825ecc24c873782fULL, 0x8ed400668c0c28c8ULL},
    /* 5^-89 */  {0xa2f67f2dfa90563bULL, 0x728900802f0f32faULL},
    /* 5^-88 */  {0xcbb41ef979346bcaULL, 0x4f2b40a03ad2ffb9ULL},
    /* 5^-87 */  {0xfea126b7d78186bcULL, 0xe2f610c84987bfa8ULL},
    /* 5^-86 */  {0x9f24b832e6b0f436ULL, 0x0dd9ca7d2df4d7c9ULL},
    /* 5^-85 */  {0xc6ede63fa05d3143ULL, 0x91503d1c79720dbbULL},
    /* 5^-84 */  {0xf8a95fcf88747d94ULL, 0x75a44c6397ce912aULL},
    /* 5^-83 */  {0x9b69dbe1b548ce7cULL, 0xc986afbe3ee11abaULL},
    /* 5^-82 */  {0xc24452da229b021bULL, 0xfbe85badce996168ULL},
    /* 5^-81 */  {0xf2d56790ab41c2a2ULL, 0xfae27299423fb9c3ULL},
    /* 5^-80 */  {0x97c560ba6b0919a5ULL, 0xdccd879fc967d41aULL},
    /* 5^-79 */  {0xbdb6b8e905cb600fULL, 0x5400e987bbc1c920ULL},
    /* 5^-78 */  {0xed246723473e3813ULL, 0x290123e9aab23b68ULL},
    /* 5^-77 */  {0x9436c0760c86e30bULL, 0xf9a0b6720aaf6521ULL},
    /* 5^-76 */  {0xb94470938fa89bceULL, 0xf808e40e8d5b3e69ULL},
    /* 5^-75 */  {0xe7958cb87392c2c2ULL, 0xb60b1d1230b20e04ULL},
    /* 5^-74 */  {0x90bd77f3483bb9b9ULL, 0xb1c6f22b5e6f48c2ULL},
    /* 5^-73 */  {0xb4ecd5f01a4aa828ULL, 0x1e38aeb6360b1af3ULL},
    /* 5^-72 */  {0xe2280b6c20dd5232ULL, 0x25c6da63c38de1b0ULL},
    /* 5^-71 */  {0x8d590723948a535fULL, 0x579c487e5a38ad0eULL},
    /* 5^-70 */  {0xb0af48ec79ace837ULL, 0x2d835a9df0c6d851ULL},
    /* 5^-69 */  {0xdcdb1b2798182244ULL, 0xf8e431456cf88e65ULL},
    /* 5^-68 */  {0x8a08f0f8bf0f156bULL, 0x1b8e9ecb641b58ffULL},
    /* 5^-67 */  {0xac8b2d36eed2dac5ULL, 0xe272467e3d222f3fULL},
    /* 5^-66 */  {0xd7adf884aa879177ULL, 0x5b0ed81dcc6abb0fULL},
    /* 5^-65 */  {0x86ccbb52ea94baeaULL, 0x98e947129fc2b4e9ULL},
    /* 5^-64 */  {0xa87fea27a539e9a5ULL, 0x3f2398d747b36224ULL},
    /* 5^-63 */  {0xd29fe4b18e88640eULL, 0x8eec7f0d19a03aadULL},
    /* 5^-62 */  {0x83a3eeeef9153e89ULL, 0x1953cf68300424acULL},
    /* 5^-61 */  {0xa48ceaaab75a8e2bULL, 0x5fa8c3423c052dd7ULL},
    /* 5^-60 */  {0xcdb02555653131b6ULL, 0x3792f412cb06794dULL},
    /* 5^-59 */  {0x808e17555f3ebf11ULL, 0xe2bbd88bbee40bd0ULL},
    /* 5^-58 */  {0xa0b19d2ab70e6ed6ULL, 0x5b6aceaeae9d0ec4ULL},
    /* 5^-57 */  {0xc8de047564d20a8bULL, 0xf245825a5a445275ULL},
    /* 5^-56 */  {0xfb158592be068d2eULL, 0xeed6e2f0f0d56712ULL},
    /* 5^-55 */  {0x9ced737bb6c4183dULL, 0x55464dd69685606bULL},
    /* 5^-54 */  {0xc428d05aa4751e4cULL, 0xaa97e14c3c26b886ULL},
    /* 5^-53 */  {0xf53304714d9265dfULL, 0xd53dd99f4b3066a8ULL},
    /* 5^-52 */  {0x993fe2c6d07b7fabULL, 0xe546a8038efe4029ULL},
    /* 5^-51 */  {0xbf8fdb78849a5f96ULL, 0xde98520472bdd033ULL},
    /* 5^-50 */  {0xef73d256a5c0f77cULL, 0x963e66858f6d4440ULL},
    /* 5^-49 */  {0x95a8637627989aadULL, 0xdde7001379a44aa8ULL},
    /* 5^-48 */  {0xbb127c53b17ec159ULL, 0x5560c018580d5d52ULL},
    /* 5^-47 */  {0xe9d71b689dde71afULL, 0xaab8f01e6e10b4a6ULL},
    /* 5^-46 */  {0x9226712162ab070dULL, 0xcab3961304ca70e8ULL},
    /* 5^-45 */  {0xb6b00d69bb55c8d1ULL, 0x3d607b97c5fd0d22ULL},
    /* 5^-44 */  {0xe45c10c42a2b3b05ULL, 0x8cb89a7db77c506aULL},
    /* 5^-43 */  {0x8eb98a7a9a5b04e3ULL, 0x77f3608e92adb242ULL},
    /* 5^-42 */  {0xb267ed1940f1c61cULL, 0x55f038b237591ed3ULL},
    /* 5^-41 */  {0xdf01e85f912e37a3ULL, 0x6b6c46dec52f6688ULL},
    /* 5^-40 */  {0x8b61313bbabce2c6ULL, 0x2323ac4b3b3da015ULL},
    /* 5^-39 */  {0xae397d8aa96c1b77ULL, 0xabec975e0a0d081aULL},
    /* 5^-38 */  {0xd9c7dced53c72255ULL, 0x96e7bd358c904a21ULL},
    /* 5^-37 */  {0x881cea14545c7575ULL, 0x7e50d64177da2e54ULL},
    /* 5^-36 */  {0xaa242499697392d2ULL, 0xdde50bd1d5d0b9e9ULL},
    /* 5^-35 */  {0xd4ad2dbfc3d07787ULL, 0x955e4ec64b44e864ULL},
    /* 5^-34 */  {0x84ec3c97da624ab4ULL, 0xbd5af13bef0b113eULL},
    /* 5^-33 */  {0xa6274bbdd0fadd61ULL, 0xecb1ad8aeacdd58eULL},
    /* 5^-32 */  {0xcfb11ead453994baULL, 0x67de18eda5814af2ULL},
    /* 5^-31 */  {0x81ceb32c4b43fcf4ULL, 0x80eacf948770ced7ULL},
    /* 5^-30 */  {0xa2425ff75e14fc31ULL, 0xa1258379a94d028dULL},
    /* 5^-29 */  {0xcad2f7f5359a3b3eULL, 0x096ee45813a04330ULL},
    /* 5^-28 */  {0xfd87b5f28300ca0dULL, 0x8bca9d6e188853fcULL},
    /* 5^-27 */  {0x9e74d1b791e07e48ULL, 0x775ea264cf55347eULL},
    /* 5^-26 */  {0xc612062576589ddaULL, 0x95364afe032a819eULL},
    /* 5^-25 */  {0xf79687aed3eec551ULL, 0x3a83ddbd83f52205ULL},
    /* 5^-24 */  {0x9abe14cd44753b52ULL, 0xc4926a9672793543ULL},
    /* 5^-23 */  {0xc16d9a0095928a27ULL, 0x75b7053c0f178294ULL},
    /* 5^-22 */  {0xf1c90080baf72cb1ULL, 0x5324c68b12dd6339ULL},
    /* 5^-21 */  {0x971da05074da7beeULL, 0xd3f6fc16ebca5e04ULL},
    /* 5^-20 */  {0xbce5086492111aeaULL, 0x88f4bb1ca6bcf585ULL},
    /* 5^-19 */  {0xec1e4a7db69561a5ULL, 0x2b31e9e3d06c32e6ULL},
    /* 5^-18 */  {0x9392ee8e921d5d07ULL, 0x3aff322e62439fd0ULL},
    /* 5^-17 */  {0xb877aa3236a4b449ULL, 0x09befeb9fad487c3ULL},
    /* 5^-16 */  {0xe69594bec44de15bULL, 0x4c2ebe687989a9b4ULL},
    /* 5^-15 */  {0x901d7cf73ab0acd9ULL, 0x0f9d37014bf60a11ULL},
    /* 5^-14 */  {0xb424dc35095cd80fULL, 0x538484c19ef38c95ULL},
    /* 5^-13 */  {0xe12e13424bb40e13ULL, 0x2865a5f206b06fbaULL},
    /* 5^-12 */  {0x8cbccc096f5088cbULL, 0xf93f87b7442e45d4ULL},
    /* 5^-11 */  {0xafebff0bcb24aafeULL, 0xf78f69a51539d749ULL},
    /* 5^-10 */  {0xdbe6fecebdedd5beULL, 0xb573440e5a884d1cULL},
    /* 5^-9 */   {0x89705f4136b4a597ULL, 0x31680a88f8953031ULL},
    /* 5^-8 */   {0xabcc77118461cefcULL, 0xfdc20d2b36ba7c3eULL},
    /* 5^-7 */   {0xd6bf94d5e57a42bcULL, 0x3d32907604691b4dULL},
    /* 5^-6 */   {0x8637bd05af6c69b5ULL, 0xa63f9a49c2c1b110ULL},
    /* 5^-5 */   {0xa7c5ac471b478423ULL, 0x0fcf80dc33721d54ULL},
    /* 5^-4 */   {0xd1b71758e219652bULL, 0xd3c36113404ea4a9ULL},
    /* 5^-3 */   {0x83126e978d4fdf3bULL, 0x645a1cac083126eaULL},
    /* 5^-2 */   {0xa3d70a3d70a3d70aULL, 0x3d70a3d70a3d70a4ULL},
    /* 5^-1 */   {0xccccccccccccccccULL, 0xcccccccccccccccdULL},
    /* 5^0 */    {0x8000000000000000ULL, 0x0000000000000000ULL},
    /* 5^1 */    {0xa000000000000000ULL, 0x0000000000000000ULL},
    /* 5^2 */    {0xc800000000000000ULL, 0x0000000000000000ULL},
    /* 5^3 */    {0xfa00000000000000ULL, 0x0000000000000000ULL},
    /* 5^4 */    {0x9c40000000000000ULL, 0x0000000000000000ULL},
    /* 5^5 */    {0xc350000000000000ULL, 0x0000000000000000ULL},
    /* 5^6 */    {0xf424000000000000ULL, 0x0000000000000000ULL},
    /* 5^7 */    {0x9896800000000000ULL, 0x0000000000000000ULL},
    /* 5^8 */    {0xbebc200000000000ULL, 0x0000000000000000ULL},
    /* 5^9 */    {0xee6b280000000000ULL, 0x0000000000000000ULL},
    /* 5^10 */   {0x9502f90000000000ULL, 0x0000000000000000ULL},
    /* 5^11 */   {0xba43b74000000000ULL, 0x0000000000000000ULL},
    /* 5^12 */   {0xe8d4a51000000000ULL, 0x0000000000000000ULL},
    /* 5^13 */   {0x9184e72a00000000ULL, 0x0000000000000000ULL},
    /* 5^14 */   {0xb5e620f480000000ULL, 0x0000000000000000ULL},
    /* 5^15 */   {0xe35fa931a0000000ULL, 0x0000000000000000ULL},
    /* 5^16 */   {0x8e1bc9bf04000000ULL, 0x0000000000000000ULL},
    /* 5^17 */   {0xb1a2bc2ec5000000ULL, 0x0000000000000000ULL},
    /* 5^18 */   {0xde0b6b3a76400000ULL, 0x0000000000000000ULL},
    /* 5^19 */   {0x8ac7230489e80000ULL, 0x0000000000000000ULL},
    /* 5^20 */   {0xad78ebc5ac620000ULL, 0x0000000000000000ULL},
    /* 5^21 */   {0xd8d726b7177a8000ULL, 0x0000000000000000ULL},
    /* 5^22 */   {0x878678326eac9000ULL, 0x0000000000000000ULL},
    /* 5^23 */   {0xa968163f0a57b400ULL, 0x0000000000000000ULL},
    /* 5^24 */   {0xd3c21bcecceda100ULL, 0x0000000000000000ULL},
    /* 5^25 */   {0x84595161401484a0ULL, 0x0000000000000000ULL},
    /* 5^26 */   {0xa56fa5b99019a5c8ULL, 0x0000000000000000ULL},
    /* 5^27 */   {0xcecb8f27f4200f3aULL, 0x0000000000000000ULL},
    /* 5^28 */   {0x813f3978f8940984ULL, 0x4000000000000000ULL},
    /* 5^29 */   {0xa18f07d736b90be5ULL, 0x5000000000000000ULL},
    /* 5^30 */   {0xc9f2c9cd04674edeULL, 0xa400000000000000ULL},
    /* 5^31 */   {0xfc6f7c4045812296ULL, 0x4d00000000000000ULL},
    /* 5^32 */   {0x9dc5ada82b70b59dULL, 0xf020000000000000ULL},
    /* 5^33 */   {0xc5371912364ce305ULL, 0x6c28000000000000ULL},
    /* 5^34 */   {0xf684df56c3e01bc6ULL, 0xc732000000000000ULL},
    /* 5^35 */   {0x9a130b963a6c115cULL, 0x3c7f400000000000ULL},
    /* 5^36 */   {0xc097ce7bc90715b3ULL, 0x4b9f100000000000ULL},
    /* 5^37 */   {0xf0bdc21abb48db20ULL, 0x1e86d40000000000ULL},
    /* 5^38 */   {0x96769950b50d88f4ULL, 0x1314448000000000ULL},
    /* 5^39 */   {0xbc143fa4e250eb31ULL, 0x17d955a000000000ULL},
    /* 5^40 */   {0xeb194f8e1ae525fdULL, 0x5dcfab0800000000ULL},
    /* 5^41 */   {0x92efd1b8d0cf37beULL, 0x5aa1cae500000000ULL},
    /* 5^42 */   {0xb7abc627050305adULL, 0xf14a3d9e40000000ULL},
    /* 5^43 */   {0xe596b7b0c643c719ULL, 0x6d9ccd05d0000000ULL},
    /* 5^44 */   {0x8f7e32ce7bea5c6fULL, 0xe4820023a2000000ULL},
    /* 5^45 */   {0xb35dbf821ae4f38bULL, 0xdda2802c8a800000ULL},
    /* 5^46 */   {0xe0352f62a19e306eULL, 0xd50b2037ad200000ULL},
    /* 5^47 */   {0x8c213d9da502de45ULL, 0x4526f422cc340000ULL},
    /* 5^48 */   {0xaf298d050e4395d6ULL, 0x9670b12b7f410000ULL},
    /* 5^49 */   {0xdaf3f04651d47b4cULL, 0x3c0cdd765f114000ULL},
    /* 5^50 */   {0x88d8762bf324cd0fULL, 0xa5880a69fb6ac800ULL},
    /* 5^51 */   {0xab0e93b6efee0053ULL, 0x8eea0d047a457a00ULL},
    /* 5^52 */   {0xd5d238a4abe98068ULL, 0x72a4904598d6d880ULL},
    /* 5^53 */   {0x85a36366eb71f041ULL, 0x47a6da2b7f864750ULL},
    /* 5^54 */   {0xa70c3c40a64e6c51ULL, 0x999090b65f67d924ULL},
    /* 5^55 */   {0xd0cf4b50cfe20765ULL, 0xfff4b4e3f741cf6dULL},
    /* 5^56 */   {0x82818f1281ed449fULL, 0xbff8f10e7a8921a4ULL},
    /* 5^57 */   {0xa321f2d7226895c7ULL, 0xaff72d52192b6a0dULL},
    /* 5^58 */   {0xcbea6f8ceb02bb39ULL, 0x9bf4f8a69f764490ULL},
    /* 5^59 */   {0xfee50b7025c36a08ULL, 0x02f236d04753d5b4ULL},
    /* 5^60 */   {0x9f4f2726179a2245ULL, 0x01d762422c946590ULL},
    /* 5^61 */   {0xc722f0ef9d80aad6ULL, 0x424d3ad2b7b97ef5ULL},
    /* 5^62 */   {0xf8ebad2b84e0d58bULL, 0xd2e0898765a7deb2ULL},
    /* 5^63 */   {0x9b934c3b330c8577ULL, 0x63cc55f49f88eb2fULL},
    /* 5^64 */   {0xc2781f49ffcfa6d5ULL, 0x3cbf6b71c76b25fbULL},
    /* 5^65 */   {0xf316271c7fc3908aULL, 0x8bef464e3945ef7aULL},
    /* 5^66 */   {0x97edd871cfda3a56ULL, 0x97758bf0e3cbb5acULL},
    /* 5^67 */   {0xbde94e8e43d0c8ecULL, 0x3d52eeed1cbea317ULL},
    /* 5^68 */   {0xed63a231d4c4fb27ULL, 0x4ca7aaa863ee4bddULL},
    /* 5^69 */   {0x945e455f24fb1cf8ULL, 0x8fe8caa93e74ef6aULL},
    /* 5^70 */   {0xb975d6b6ee39e436ULL, 0xb3e2fd538e122b44ULL},
    /* 5^71 */   {0xe7d34c64a9c85d44ULL, 0x60dbbca87196b616ULL},
    /* 5^72 */   {0x90e40fbeea1d3a4aULL, 0xbc8955e946fe31cdULL},
    /* 5^73 */   {0xb51d13aea4a488ddULL, 0x6babab6398bdbe41ULL},
    /* 5^74 */   {0xe264589a4dcdab14ULL, 0xc696963c7eed2dd1ULL},
    /* 5^75 */   {0x8d7eb76070a08aecULL, 0xfc1e1de5cf543ca2ULL},
    /* 5^76 */   {0xb0de65388cc8ada8ULL, 0x3b25a55f43294bcbULL},
    /* 5^77 */   {0xdd15fe86affad912ULL, 0x49ef0eb713f39ebeULL},
    /* 5^78 */   {0x8a2dbf142dfcc7abULL, 0x6e3569326c784337ULL},
    /* 5^79 */   {0xacb92ed9397bf996ULL, 0x49c2c37f07965404ULL},
    /* 5^80 */   {0xd7e77a8f87daf7fbULL, 0xdc33745ec97be906ULL},
    /* 5^81 */   {0x86f0ac99b4e8dafdULL, 0x69a028bb3ded71a3ULL},
    /* 5^82 */   {0xa8acd7c0222311bcULL, 0xc40832ea0d68ce0cULL},
    /* 5^83 */   {0xd2d80db02aabd62bULL, 0xf50a3fa490c30190ULL},
    /* 5^84 */   {0x83c7088e1aab65dbULL, 0x792667c6da79e0faULL},
    /* 5^85 */   {0xa4b8cab1a1563f52ULL, 0x577001b891185938ULL},
    /* 5^86 */   {0xcde6fd5e09abcf26ULL, 0xed4c0226b55e6f86ULL},
    /* 5^87 */   {0x80b05e5ac60b6178ULL, 0x544f8158315b05b4ULL},
    /* 5^88 */   {0xa0dc75f1778e39d6ULL, 0x696361ae3db1c721ULL},
    /* 5^89 */   {0xc913936dd571c84cULL, 0x03bc3a19cd1e38e9ULL},
    /* 5^90 */   {0xfb5878494ace3a5fULL, 0x04ab48a04065c723ULL},
    /* 5^91 */   {0x9d174b2dcec0e47bULL, 0x62eb0d64283f9c76ULL},
    /* 5^92 */   {0xc45d1df942711d9aULL, 0x3ba5d0bd324f8394ULL},
    /* 5^93 */   {0xf5746577930d6500ULL, 0xca8f44ec7ee36479ULL},
    /* 5^94 */   {0x9968bf6abbe85f20ULL, 0x7e998b13cf4e1ecbULL},
    /* 5^95 */   {0xbfc2ef456ae276e8ULL, 0x9e3fedd8c321a67eULL},
    /* 5^96 */   {0xefb3ab16c59b14a2ULL, 0xc5cfe94ef3ea101eULL},
    /* 5^97 */   {0x95d04aee3b80ece5ULL, 0xbba1f1d158724a12ULL},
    /* 5^98 */   {0xbb445da9ca61281fULL, 0x2a8a6e45ae8edc97ULL},
    /* 5^99 */   {0xea1575143cf97226ULL, 0xf52d09d71a3293bdULL},
    /* 5^100 */  {0x924d692ca61be758ULL, 0x593c2626705f9c56ULL},
    /* 5^101 */  {0xb6e0c377cfa2e12eULL, 0x6f8b2fb00c77836cULL},
    /* 5^102 */  {0xe498f455c38b997aULL, 0x0b6dfb9c0f956447ULL},
    /* 5^103 */  {0x8edf98b59a373fecULL, 0x4724bd4189bd5eacULL},
    /* 5^104 */  {0xb2977ee300c50fe7ULL, 0x58edec91ec2cb657ULL},
    /* 5^105 */  {0xdf3d5e9bc0f653e1ULL, 0x2f2967b66737e3edULL},
    /* 5^106 */  {0x8b865b215899f46cULL, 0xbd79e0d20082ee74ULL},
    /* 5^107 */  {0xae67f1e9aec07187ULL, 0xecd8590680a3aa11ULL},
    /* 5^108 */  {0xda01ee641a708de9ULL, 0xe80e6f4820cc9495ULL},
    /* 5^109 */  {0x884134fe908658b2ULL, 0x3109058d147fdcddULL},
    /* 5^110 */  {0xaa51823e34a7eedeULL, 0xbd4b46f0599fd415ULL},
    /* 5^111 */  {0xd4e5e2cdc1d1ea96ULL, 0x6c9e18ac7007c91aULL},
    /* 5^112 */  {0x850fadc09923329eULL, 0x03e2cf6bc604ddb0ULL},
    /* 5^113 */  {0xa6539930bf6bff45ULL, 0x84db8346b786151cULL},
    /* 5^114 */  {0xcfe87f7cef46ff16ULL, 0xe612641865679a63ULL},
    /* 5^115 */  {0x81f14fae158c5f6eULL, 0x4fcb7e8f3f60c07eULL},
    /* 5^116 */  {0xa26da3999aef7749ULL, 0xe3be5e330f38f09dULL},
    /* 5^117 */  {0xcb090c8001ab551cULL, 0x5cadf5bfd3072cc5ULL},
    /* 5^118 */  {0xfdcb4fa002162a63ULL, 0x73d9732fc7c8f7f6ULL},
    /* 5^119 */  {0x9e9f11c4014dda7eULL, 0x2867e7fddcdd9afaULL},
    /* 5^120 */  {0xc646d63501a1511dULL, 0xb281e1fd541501b8ULL},
    /* 5^121 */  {0xf7d88bc24209a565ULL, 0x1f225a7ca91a4226ULL},
    /* 5^122 */  {0x9ae757596946075fULL, 0x3375788de9b06958ULL},
    /* 5^123 */  {0xc1a12d2fc3978937ULL, 0x0052d6b1641c83aeULL},
    /* 5^124 */  {0xf209787bb47d6b84ULL, 0xc0678c5dbd23a49aULL},
    /* 5^125 */  {0x9745eb4d50ce6332ULL, 0xf840b7ba963646e0ULL},
    /* 5^126 */  {0xbd176620a501fbffULL, 0xb650e5a93bc3d898ULL},
    /* 5^127 */  {0xec5d3fa8ce427affULL, 0xa3e51f138ab4cebeULL},
    /* 5^128 */  {0x93ba47c980e98cdfULL, 0xc66f336c36b10137ULL},
    /* 5^129 */  {0xb8a8d9bbe123f017ULL, 0xb80b0047445d4184ULL},
    /* 5^130 */  {0xe6d3102ad96cec1dULL, 0xa60dc059157491e5ULL},
    /* 5^131 */  {0x9043ea1ac7e41392ULL, 0x87c89837ad68db2fULL},
    /* 5^132 */  {0xb454e4a179dd1877ULL, 0x29babe4598c311fbULL},
    /* 5^133 */  {0xe16a1dc9d8545e94ULL, 0xf4296dd6fef3d67aULL},
    /* 5^134 */  {0x8ce2529e2734bb1dULL, 0x1899e4a65f58660cULL},
    /* 5^135 */  {0xb01ae745b101e9e4ULL, 0x5ec05dcff72e7f8fULL},
    /* 5^136 */  {0xdc21a1171d42645dULL, 0x76707543f4fa1f73ULL},
    /* 5^137 */  {0x899504ae72497ebaULL, 0x6a06494a791c53a8ULL},
    /* 5^138 */  {0xabfa45da0edbde69ULL, 0x0487db9d17636892ULL},
    /* 5^139 */  {0xd6f8d7509292d603ULL, 0x45a9d2845d3c42b6ULL},
    /* 5^140 */  {0x865b86925b9bc5c2ULL, 0x0b8a2392ba45a9b2ULL},
    /* 5^141 */  {0xa7f26836f282b732ULL, 0x8e6cac7768d7141eULL},
    /* 5^142 */  {0xd1ef0244af2364ffULL, 0x3207d795430cd926ULL},
    /* 5^143 */  {0x8335616aed761f1fULL, 0x7f44e6bd49e807b8ULL},
    /* 5^144 */  {0xa402b9c5a8d3a6e7ULL, 0x5f16206c9c6209a6ULL},
    /* 5^145 */  {0xcd036837130890a1ULL, 0x36dba887c37a8c0fULL},
    /* 5^146 */  {0x802221226be55a64ULL, 0xc2494954da2c9789ULL},
    /* 5^147 */  {0xa02aa96b06deb0fdULL, 0xf2db9baa10b7bd6cULL},
    /* 5^148 */  {0xc83553c5c8965d3dULL, 0x6f92829494e5acc7ULL},
    /* 5^149 */  {0xfa42a8b73abbf48cULL, 0xcb772339ba1f17f9ULL},
    /* 5^150 */  {0x9c69a97284b578d7ULL, 0xff2a760414536efbULL},
    /* 5^151 */  {0xc38413cf25e2d70dULL, 0xfef5138519684abaULL},
    /* 5^152 */  {0xf46518c2ef5b8cd1ULL, 0x7eb258665fc25d69ULL},
    /* 5^153 */  {0x98bf2f79d5993802ULL, 0xef2f773ffbd97a61ULL},
    /* 5^154 */  {0xbeeefb584aff8603ULL, 0xaafb550ffacfd8faULL},
    /* 5^155 */  {0xeeaaba2e5dbf6784ULL, 0x95ba2a53f983cf38ULL},
    /* 5^156 */  {0x952ab45cfa97a0b2ULL, 0xdd945a747bf26183ULL},
    /* 5^157 */  {0xba756174393d88dfULL, 0x94f971119aeef9e4ULL},
    /* 5^158 */  {0xe912b9d1478ceb17ULL, 0x7a37cd5601aab85dULL},
    /* 5^159 */  {0x91abb422ccb812eeULL, 0xac62e055c10ab33aULL},
    /* 5^160 */  {0xb616a12b7fe617aaULL, 0x577b986b314d6009ULL},
    /* 5^161 */  {0xe39c49765fdf9d94ULL, 0xed5a7e85fda0b80bULL},
    /* 5^162 */  {0x8e41ade9fbebc27dULL, 0x14588f13be847307ULL},
    /* 5^163 */  {0xb1d219647ae6b31cULL, 0x596eb2d8ae258fc8ULL},
    /* 5^164 */  {0xde469fbd99a05fe3ULL, 0x6fca5f8ed9aef3bbULL},
    /* 5^165 */  {0x8aec23d680043beeULL, 0x25de7bb9480d5854ULL},
    /* 5^166 */  {0xada72ccc20054ae9ULL, 0xaf561aa79a10ae6aULL},
    /* 5^167 */  {0xd910f7ff28069da4ULL, 0x1b2ba1518094da04ULL},
    /* 5^168 */  {0x87aa9aff79042286ULL, 0x90fb44d2f05d0842ULL},
    /* 5^169 */  {0xa99541bf57452b28ULL, 0x353a1607ac744a53ULL},
    /* 5^170 */  {0xd3fa922f2d1675f2ULL, 0x42889b8997915ce8ULL},
    /* 5^171 */  {0x847c9b5d7c2e09b7ULL, 0x69956135febada11ULL},
    /* 5^172 */  {0xa59bc234db398c25ULL, 0x43fab9837e699095ULL},
    /* 5^173 */  {0xcf02b2c21207ef2eULL, 0x94f967e45e03f4bbULL},
    /* 5^174 */  {0x8161afb94b44f57dULL, 0x1d1be0eebac278f5ULL},
    /* 5^175 */  {0xa1ba1ba79e1632dcULL, 0x6462d92a69731732ULL},
    /* 5^176 */  {0xca28a291859bbf93ULL, 0x7d7b8f7503cfdcfeULL},
    /* 5^177 */  {0xfcb2cb35e702af78ULL, 0x5cda735244c3d43eULL},
    /* 5^178 */  {0x9defbf01b061adabULL, 0x3a0888136afa64a7ULL},
    /* 5^179 */  {0xc56baec21c7a1916ULL, 0x088aaa1845b8fdd0ULL},
    /* 5^180 */  {0xf6c69a72a3989f5bULL, 0x8aad549e57273d45ULL},
    /* 5^181 */  {0x9a3c2087a63f6399ULL, 0x36ac54e2f678864bULL},
    /* 5^182 */  {0xc0cb28a98fcf3c7fULL, 0x84576a1bb416a7ddULL},
    /* 5^183 */  {0xf0fdf2d3f3c30b9fULL, 0x656d44a2a11c51d5ULL},
    /* 5^184 */  {0x969eb7c47859e743ULL, 0x9f644ae5a4b1b325ULL},
    /* 5^185 */  {0xbc4665b596706114ULL, 0x873d5d9f0dde1feeULL},
    /* 5^186 */  {0xeb57ff22fc0c7959ULL, 0xa90cb506d155a7eaULL},
    /* 5^187 */  {0x9316ff75dd87cbd8ULL, 0x09a7f12442d588f2ULL},
    /* 5^188 */  {0xb7dcbf5354e9beceULL, 0x0c11ed6d538aeb2fULL},
    /* 5^189 */  {0xe5d3ef282a242e81ULL, 0x8f1668c8a86da5faULL},
    /* 5^190 */  {0x8fa475791a569d10ULL, 0xf96e017d694487bcULL},
    /* 5^191 */  {0xb38d92d760ec4455ULL, 0x37c981dcc395a9acULL},
    /* 5^192 */  {0xe070f78d3927556aULL, 0x85bbe253f47b1417ULL},
    /* 5^193 */  {0x8c469ab843b89562ULL, 0x93956d7478ccec8eULL},
    /* 5^194 */  {0xaf58416654a6babbULL, 0x387ac8d1970027b2ULL},
    /* 5^195 */  {0xdb2e51bfe9d0696aULL, 0x06997b05fcc0319eULL},
    /* 5^196 */  {0x88fcf317f22241e2ULL, 0x441fece3bdf81f03ULL},
    /* 5^197 */  {0xab3c2fddeeaad25aULL, 0xd527e81cad7626c3ULL},
    /* 5^198 */  {0xd60b3bd56a5586f1ULL, 0x8a71e223d8d3b074ULL},
    /* 5^199 */  {0x85c7056562757456ULL, 0xf6872d5667844e49ULL},
    /* 5^200 */  {0xa738c6bebb12d16cULL, 0xb428f8ac016561dbULL},
    /* 5^201 */  {0xd106f86e69d785c7ULL, 0xe13336d701beba52ULL},
    /* 5^202 */  {0x82a45b450226b39cULL, 0xecc0024661173473ULL},
    /* 5^203 */  {0xa34d721642b06084ULL, 0x27f002d7f95d0190ULL},
    /* 5^204 */  {0xcc20ce9bd35c78a5ULL, 0x31ec038df7b441f4ULL},
    /* 5^205 */  {0xff290242c83396ceULL, 0x7e67047175a15271ULL},
    /* 5^206 */  {0x9f79a169bd203e41ULL, 0x0f0062c6e984d386ULL},
    /* 5^207 */  {0xc75809c42c684dd1ULL, 0x52c07b78a3e60868ULL},
    /* 5^208 */  {0xf92e0c3537826145ULL, 0xa7709a56ccdf8a82ULL},
    /* 5^209 */  {0x9bbcc7a142b17ccbULL, 0x88a66076400bb691ULL},
    /* 5^210 */  {0xc2abf989935ddbfeULL, 0x6acff893d00ea435ULL},
    /* 5^211 */  {0xf356f7ebf83552feULL, 0x0583f6b8c4124d43ULL},
    /* 5^212 */  {0x98165af37b2153deULL, 0xc3727a337a8b704aULL},
    /* 5^213 */  {0xbe1bf1b059e9a8d6ULL, 0x744f18c0592e4c5cULL},
    /* 5^214 */  {0xeda2ee1c7064130cULL, 0x1162def06f79df73ULL},
    /* 5^215 */  {0x9485d4d1c63e8be7ULL, 0x8addcb5645ac2ba8ULL},
    /* 5^216 */  {0xb9a74a0637ce2ee1ULL, 0x6d953e2bd7173692ULL},
    /* 5^217 */  {0xe8111c87c5c1ba99ULL, 0xc8fa8db6ccdd0437ULL},
    /* 5^218 */  {0x910ab1d4db9914a0ULL, 0x1d9c9892400a22a2ULL},
    /* 5^219 */  {0xb54d5e4a127f59c8ULL, 0x2503beb6d00cab4bULL},
    /* 5^220 */  {0xe2a0b5dc971f303aULL, 0x2e44ae64840fd61dULL},
    /* 5^221 */  {0x8da471a9de737e24ULL, 0x5ceaecfed289e5d2ULL},
    /* 5^222 */  {0xb10d8e1456105dadULL, 0x7425a83e872c5f47ULL},
    /* 5^223 */  {0xdd50f1996b947518ULL, 0xd12f124e28f77719ULL},
    /* 5^224 */  {0x8a5296ffe33cc92fULL, 0x82bd6b70d99aaa6fULL},
    /* 5^225 */  {0xace73cbfdc0bfb7bULL, 0x636cc64d1001550bULL},
    /* 5^226 */  {0xd8210befd30efa5aULL, 0x3c47f7e05401aa4eULL},
    /* 5^227 */  {0x8714a775e3e95c78ULL, 0x65acfaec34810a71ULL},
    /* 5^228 */  {0xa8d9d1535ce3b396ULL, 0x7f1839a741a14d0dULL},
    /* 5^229 */  {0xd31045a8341ca07cULL, 0x1ede48111209a050ULL},
    /* 5^230 */  {0x83ea2b892091e44dULL, 0x934aed0aab460432ULL},
    /* 5^231 */  {0xa4e4b66b68b65d60ULL, 0xf81da84d5617853fULL},
    /* 5^232 */  {0xce1de40642e3f4b9ULL, 0x36251260ab9d668eULL},
    /* 5^233 */  {0x80d2ae83e9ce78f3ULL, 0xc1d72b7c6b426019ULL},
    /* 5^234 */  {0xa1075a24e4421730ULL, 0xb24cf65b8612f81fULL},
    /* 5^235 */  {0xc94930ae1d529cfcULL, 0xdee033f26797b627ULL},
    /* 5^236 */  {0xfb9b7cd9a4a7443cULL, 0x169840ef017da3b1ULL},
    /* 5^237 */  {0x9d412e0806e88aa5ULL, 0x8e1f289560ee864eULL},
    /* 5^238 */  {0xc491798a08a2ad4eULL, 0xf1a6f2bab92a27e2ULL},
    /* 5^239 */  {0xf5b5d7ec8acb58a2ULL, 0xae10af696774b1dbULL},
    /* 5^240 */  {0x9991a6f3d6bf1765ULL, 0xacca6da1e0a8ef29ULL},
    /* 5^241 */  {0xbff610b0cc6edd3fULL, 0x17fd090a58d32af3ULL},
    /* 5^242 */  {0xeff394dcff8a948eULL, 0xddfc4b4cef07f5b0ULL},
    /* 5^243 */  {0x95f83d0a1fb69cd9ULL, 0x4abdaf101564f98eULL},
    /* 5^244 */  {0xbb764c4ca7a4440fULL, 0x9d6d1ad41abe37f1ULL},
    /* 5^245 */  {0xea53df5fd18d5513ULL, 0x84c86189216dc5edULL},
    /* 5^246 */  {0x92746b9be2f8552cULL, 0x32fd3cf5b4e49bb4ULL},
    /* 5^247 */  {0xb7118682dbb66a77ULL, 0x3fbc8c33221dc2a1ULL},
    /* 5^248 */  {0xe4d5e82392a40515ULL, 0x0fabaf3feaa5334aULL},
    /* 5^249 */  {0x8f05b1163ba6832dULL, 0x29cb4d87f2a7400eULL},
    /* 5^250 */  {0xb2c71d5bca9023f8ULL, 0x743e20e9ef511012ULL},
    /* 5^251 */  {0xdf78e4b2bd342cf6ULL, 0x914da9246b255416ULL},
    /* 5^252 */  {0x8bab8eefb6409c1aULL, 0x1ad089b6c2f7548eULL},
    /* 5^253 */  {0xae9672aba3d0c320ULL, 0xa184ac2473b529b1ULL},
    /* 5^254 */  {0xda3c0f568cc4f3e8ULL, 0xc9e5d72d90a2741eULL},
    /* 5^255 */  {0x8865899617fb1871ULL, 0x7e2fa67c7a658892ULL},
    /* 5^256 */  {0xaa7eebfb9df9de8dULL, 0xddbb901b98feeab7ULL},
    /* 5^257 */  {0xd51ea6fa85785631ULL, 0x552a74227f3ea565ULL},
    /* 5^258 */  {0x8533285c936b35deULL, 0xd53a88958f87275fULL},
    /* 5^259 */  {0xa67ff273b8460356ULL, 0x8a892abaf368f137ULL},
    /* 5^260 */  {0xd01fef10a657842cULL, 0x2d2b7569b0432d85ULL},
    /* 5^261 */  {0x8213f56a67f6b29bULL, 0x9c3b29620e29fc73ULL},
    /* 5^262 */  {0xa298f2c501f45f42ULL, 0x8349f3ba91b47b8fULL},
    /* 5^263 */  {0xcb3f2f7642717713ULL, 0x241c70a936219a73ULL},
    /* 5^264 */  {0xfe0efb53d30dd4d7ULL, 0xed238cd383aa0110ULL},
    /* 5^265 */  {0x9ec95d1463e8a506ULL, 0xf4363804324a40aaULL},
    /* 5^266 */  {0xc67bb4597ce2ce48ULL, 0xb143c6053edcd0d5ULL},
    /* 5^267 */  {0xf81aa16fdc1b81daULL, 0xdd94b7868e94050aULL},
    /* 5^268 */  {0x9b10a4e5e9913128ULL, 0xca7cf2b4191c8326ULL},
    /* 5^269 */  {0xc1d4ce1f63f57d72ULL, 0xfd1c2f611f63a3f0ULL},
    /* 5^270 */  {0xf24a01a73cf2dccfULL, 0xbc633b39673c8cecULL},
    /* 5^271 */  {0x976e41088617ca01ULL, 0xd5be0503e085d813ULL},
    /* 5^272 */  {0xbd49d14aa79dbc82ULL, 0x4b2d8644d8a74e18ULL},
    /* 5^273 */  {0xec9c459d51852ba2ULL, 0xddf8e7d60ed1219eULL},
    /* 5^274 */  {0x93e1ab8252f33b45ULL, 0xcabb90e5c942b503ULL},
    /* 5^275 */  {0xb8da1662e7b00a17ULL, 0x3d6a751f3b936243ULL},
    /* 5^276 */  {0xe7109bfba19c0c9dULL, 0x0cc512670a783ad4ULL},
    /* 5^277 */  {0x906a617d450187e2ULL, 0x27fb2b80668b24c5ULL},
    /* 5^278 */  {0xb484f9dc9641e9daULL, 0xb1f9f660802dedf6ULL},
    /* 5^279 */  {0xe1a63853bbd26451ULL, 0x5e7873f8a0396973ULL},
    /* 5^280 */  {0x8d07e33455637eb2ULL, 0xdb0b487b6423e1e8ULL},
    /* 5^281 */  {0xb049dc016abc5e5fULL, 0x91ce1a9a3d2cda62ULL},
    /* 5^282 */  {0xdc5c5301c56b75f7ULL, 0x7641a140cc7810fbULL},
    /* 5^283 */  {0x89b9b3e11b6329baULL, 0xa9e904c87fcb0a9dULL},
    /* 5^284 */  {0xac2820d9623bf429ULL, 0x546345fa9fbdcd44ULL},
    /* 5^285 */  {0xd732290fbacaf133ULL, 0xa97c177947ad4095ULL},
    /* 5^286 */  {0x867f59a9d4bed6c0ULL, 0x49ed8eabcccc485dULL},
    /* 5^287 */  {0xa81f301449ee8c70ULL, 0x5c68f256bfff5a74ULL},
    /* 5^288 */  {0xd226fc195c6a2f8cULL, 0x73832eec6fff3111ULL},
    /* 5^289 */  {0x83585d8fd9c25db7ULL, 0xc831fd53c5ff7eabULL},
    /* 5^290 */  {0xa42e74f3d032f525ULL, 0xba3e7ca8b77f5e55ULL},
    /* 5^291 */  {0xcd3a1230c43fb26fULL, 0x28ce1bd2e55f35ebULL},
    /* 5^292 */  {0x80444b5e7aa7cf85ULL, 0x7980d163cf5b81b3ULL},
    /* 5^293 */  {0xa0555e361951c366ULL, 0xd7e105bcc332621fULL},
    /* 5^294 */  {0xc86ab5c39fa63440ULL, 0x8dd9472bf3fefaa7ULL},
    /* 5^295 */  {0xfa856334878fc150ULL, 0xb14f98f6f0feb951ULL},
    /* 5^296 */  {0x9c935e00d4b9d8d2ULL, 0x6ed1bf9a569f33d3ULL},
    /* 5^297 */  {0xc3b8358109e84f07ULL, 0x0a862f80ec4700c8ULL},
    /* 5^298 */  {0xf4a642e14c6262c8ULL, 0xcd27bb612758c0faULL},
    /* 5^299 */  {0x98e7e9cccfbd7dbdULL, 0x8038d51cb897789cULL},
    /* 5^300 */  {0xbf21e44003acdd2cULL, 0xe0470a63e6bd56c3ULL},
    /* 5^301 */  {0xeeea5d5004981478ULL, 0x1858ccfce06cac74ULL},
    /* 5^302 */  {0x95527a5202df0ccbULL, 0x0f37801e0c43ebc8ULL},
    /* 5^303 */  {0xbaa718e68396cffdULL, 0xd30560258f54e6baULL},
    /* 5^304 */  {0xe950df20247c83fdULL, 0x47c6b82ef32a2069ULL},
    /* 5^305 */  {0x91d28b7416cdd27eULL, 0x4cdc331d57fa5441ULL},
    /* 5^306 */  {0xb6472e511c81471dULL, 0xe0133fe4adf8e952ULL},
    /* 5^307 */  {0xe3d8f9e563a198e5ULL, 0x58180fddd97723a6ULL},
    /* 5^308 */  {0x8e679c2f5e44ff8fULL, 0x570f09eaa7ea7648ULL},
};

/* ============================================================================
 * Eisel-Lemire algorithm core
 * ============================================================================ */

/*
 * Core Eisel-Lemire conversion routine.
 *
 * Takes a decimal mantissa and exponent, returns the IEEE 754 double.
 * Returns false if the exponent is outside the table, in which case the
 * caller should fall back to a slower but always-correct method.
 */
static bool
eisel_lemire64(uint64_t mantissa, int64_t exp10, bool negative, double *result)
{
    /* Handle zero */
    if (mantissa == 0) {
        *result = negative ? -0.0 : 0.0;
        return true;
    }

    /* Check exponent bounds */
    if (exp10 < FASTFLOAT_SMALLEST_POWER || exp10 > FASTFLOAT_LARGEST_POWER) {
        return false;
    }

    /* Normalize the mantissa (shift left until MSB is set) */
    int lz = clz64(mantissa);
    mantissa <<= lz;

    /* Get the power of 5 from the lookup table */
    int table_idx = (int)exp10 - FASTFLOAT_SMALLEST_POWER;
    uint64_t pow5_hi = POWERS_OF_FIVE_128[table_idx][0];
    uint64_t pow5_lo = POWERS_OF_FIVE_128[table_idx][1];

    /* Compute mantissa * 5^exp10 using 128-bit multiplication */
    uint64_t hi1 = mul128_upper64(mantissa, pow5_lo);
    uint64_t hi2, lo2;
    mul128(mantissa, pow5_hi, &hi2, &lo2);

    uint64_t sum = hi1 + lo2;
    uint64_t high = hi2 + (sum < hi1 ? 1 : 0);

    /* Compute the binary exponent */
    int exp2 = (int)(((152170 + 65536) * exp10) >> 16) + 1024 + 63 - lz;

    /* Normalize: ensure high bit is in position 63 */
    if ((high >> 63) == 0) {
        high = (high << 1) | (sum >> 63);
        exp2--;
    }

    uint64_t mantissa_out;
    if (exp2 <= 0) {
        /* Subnormal or zero */
        if (exp2 < -52) {
            *result = negative ? -0.0 : 0.0;
            return true;
        }
        /*
         * At most 19 digits are never exactly halfway between two subnormals,
         * so the round bit alone decides. Rounding up to 2^52 sets the lowest
         * exponent bit, which makes the result DBL_MIN.
         */
        mantissa_out = high >> (11 - exp2);
        mantissa_out = (mantissa_out + 1) >> 1;
        exp2 = 0;
    } else {
        /* Round to 53 bits */
        mantissa_out = high >> 11;
        uint64_t round_bit = (high >> 10) & 1;
        /*
         * The bits below sum are left out: for a tie with a negative exponent
         * they hold only the error of the rounded-up table entry.
         */
        uint64_t sticky = (high & 0x3FF) | sum;

        /*
         * Round to nearest, ties to even. Branch-free because the parity that
         * decides a tie is unpredictable.
         */
        mantissa_out += round_bit & ((sticky != 0) | mantissa_out);
        if (mantissa_out == (1ULL << 53)) {
            mantissa_out = 1ULL << 52;
            exp2++;
        }

        /* Check for overflow */
        if (exp2 >= 2047) {
            *result = negative ? -HUGE_VAL : HUGE_VAL;
            return true;
        }

        /* Remove implicit bit */
        mantissa_out &= ~(1ULL << 52);
    }

    /* Assemble the IEEE 754 double */
    uint64_t bits = mantissa_out | ((uint64_t)exp2 << 52);
    if (negative) {
        bits |= (1ULL << 63);
    }

    union { uint64_t u; double d; } u;
    u.u = bits;
    *result = u.d;
    return true;
}

/* ============================================================================
 * String parsing
 * ============================================================================ */

static inline bool
is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static inline bool
is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static inline bool
is_digit_in_base(char c, bool hex)
{
    return hex ? ISXDIGIT((unsigned char)c) : is_digit(c);
}

/*
 * Skip the underscore that Ruby allows between two digits of a number.
 * The character before p must be a digit.
 */
static inline const char *
skip_digit_separator(const char *p, bool hex)
{
    return RB_UNLIKELY(*p == '_') && is_digit_in_base(p[1], hex) ? p + 1 : p;
}

/*
 * Parse a decimal floating point number from a null-terminated string without
 * leading whitespace. Stops at the first character that cannot continue it, or
 * at the 20th significant digit, where only too_many_digits is set.
 */
static void
parse_decimal(const char *p, uint64_t *mantissa, int64_t *exp10,
              bool *negative, bool *valid, bool *too_many_digits)
{
    uint64_t mant = 0;
    int64_t exp = 0;
    bool has_dot = false;
    bool has_digits = false;
    int digit_count = 0;

    *valid = false;
    *negative = false;
    *too_many_digits = false;

    /* Parse sign */
    if (*p == '-') {
        *negative = true;
        p++;
    } else if (*p == '+') {
        p++;
    }

    /* Parse digits and decimal point */
    for (;;) {
        char c = *p;
        if (is_digit(c)) {
            has_digits = true;
            if (mant != 0 || c != '0') {
                digit_count++;
            }
            if (digit_count > 19) {
                *too_many_digits = true;
                return;
            }
            mant = mant * 10 + (c - '0');
            if (has_dot) exp--;
            p = skip_digit_separator(p + 1, false);
        } else if (c == '.' && !has_dot) {
            has_dot = true;
            p++;
        } else {
            break;
        }
    }

    if (!has_digits) {
        return;
    }

    /* Parse exponent */
    if (*p == 'e' || *p == 'E') {
        p++;
        bool exp_negative = false;
        int64_t exp_value = 0;

        if (*p == '-') {
            exp_negative = true;
            p++;
        } else if (*p == '+') {
            p++;
        }

        while (is_digit(*p)) {
            /* Capped above any digit count, which the exponent can cancel out */
            if (exp_value < 100000000000000000LL) {
                exp_value = exp_value * 10 + (*p - '0');
            }
            p = skip_digit_separator(p + 1, false);
        }

        exp += exp_negative ? -exp_value : exp_value;
    }

    *mantissa = mant;
    *exp10 = exp;
    *valid = true;
}

/*
 * Call glibc strtod. It stops at any underscore: if Ruby allows that one, call
 * it again on a copy of the number without such underscores.
 */
static double
strtod_with_underscores(const char *p, bool hex)
{
    /* Text after the number can be long, so do not search it for underscores */
    char *stop;
    double value = strtod(p, &stop);
    if (!is_digit_in_base(stop[-1], hex) || skip_digit_separator(stop, hex) == stop) {
        return value;
    }

    size_t length = strspn(p, hex ? "+-.0123456789abcdefABCDEFxXpP_" : "+-.0123456789eE_");
    const char *end = p + length;

    /* No Ruby allocation: it can run the GC, which may move the parsed String */
    char stack_buffer[256];
    size_t size = length + 1;
    char *buffer = size <= sizeof(stack_buffer) ? stack_buffer : malloc(size);
    if (buffer == NULL) {
        rb_memerror();
    }

    char *out = buffer;
    while (p < end) {
        *out++ = *p;
        p = is_digit_in_base(*p, hex) ? skip_digit_separator(p + 1, hex) : p + 1;
    }
    *out = '\0';

    value = strtod(buffer, NULL);
    if (buffer != stack_buffer) {
        free(buffer);
    }
    return value;
}

/*
 * Ultra-fast path for small integers (0-999).
 * Returns true if handled, false to continue with regular parsing.
 */
static inline bool
try_small_integer_fast_path(const char *p, double *result)
{
    bool negative = false;

    /* Handle optional sign */
    if (*p == '-') {
        negative = true;
        p++;
    } else if (*p == '+') {
        p++;
    }

    /* Must start with a digit */
    if (!is_digit(*p)) {
        return false;
    }

    /* Parse up to 3 digits */
    uint64_t val = *p++ - '0';

    if (is_digit(*p)) {
        val = val * 10 + (*p++ - '0');
        if (is_digit(*p)) {
            val = val * 10 + (*p++ - '0');
        }
    }

    /* Must end with null, whitespace, or end of number */
    if (*p != '\0' && !is_space(*p)) {
        return false;  /* Has decimal point, exponent, or more digits */
    }

    *result = negative ? -(double)val : (double)val;
    return true;
}

/*
 * Ultra-fast path for simple decimals like "1.5", "9.99", "3.14".
 * Handles patterns: D.D, D.DD, D.DDD, DD.D, DD.DD (up to 3 integer + 3 decimal digits)
 * These are the most common float formats in real Ruby applications.
 */
static inline bool
try_simple_decimal_fast_path(const char *p, double *result)
{
    bool negative = false;
    uint64_t mantissa = 0;
    int frac_digits = 0;

    /* Handle optional sign */
    if (*p == '-') {
        negative = true;
        p++;
    } else if (*p == '+') {
        p++;
    }

    /* Must start with a digit */
    if (!is_digit(*p)) {
        return false;
    }

    /* Parse integer part (up to 3 digits) */
    mantissa = *p++ - '0';
    if (is_digit(*p)) {
        mantissa = mantissa * 10 + (*p++ - '0');
        if (is_digit(*p)) {
            mantissa = mantissa * 10 + (*p++ - '0');
            if (is_digit(*p)) {
                return false;  /* Too many integer digits, use regular path */
            }
        }
    }

    /* Must have decimal point */
    if (*p != '.') {
        return false;  /* No decimal point, try integer path instead */
    }
    p++;

    /* Must have at least one fractional digit */
    if (!is_digit(*p)) {
        return false;
    }

    /* Parse fractional part (up to 3 digits for speed) */
    mantissa = mantissa * 10 + (*p++ - '0');
    frac_digits = 1;

    if (is_digit(*p)) {
        mantissa = mantissa * 10 + (*p++ - '0');
        frac_digits = 2;
        if (is_digit(*p)) {
            mantissa = mantissa * 10 + (*p++ - '0');
            frac_digits = 3;
            if (is_digit(*p)) {
                return false;  /* Too many fractional digits, use regular path */
            }
        }
    }

    /* Must end cleanly (no exponent) */
    if (*p != '\0' && !is_space(*p)) {
        return false;
    }

    /*
     * At most 6 digits, so mantissa <= 999999 and the divisor <= 1000 are both
     * exact doubles. The division is then the only operation that rounds.
     */
    double val = (double)mantissa / EXACT_POWERS_OF_10[frac_digits];
    *result = negative ? -val : val;
    return true;
}

/*
 * Exact power-of-10 fast path.
 * For small mantissas and exponents in [-22, 22], we can compute exactly.
 *
 * Based on insight from Nigel Tao's blog:
 * "If the mantissa fits within 53 bits and the exponent is among the first
 * 23 powers of 10, the value is exactly representable as an f64."
 */
static inline bool
try_exact_pow10_fast_path(uint64_t mantissa, int64_t exp10, bool negative, double *result)
{
    /* Zero is always exact */
    if (mantissa == 0) {
        *result = negative ? -0.0 : 0.0;
        return true;
    }

    /*
     * For positive exponents: mantissa * 10^exp must fit in 53 bits.
     * We check: mantissa <= 2^53 / 10^exp
     */
    if (exp10 >= 0 && exp10 <= MAX_EXACT_POW10) {
        /* Check if mantissa * 10^exp10 would overflow 53-bit precision */
        double m = (double)mantissa;
        double p = EXACT_POWERS_OF_10[exp10];
        double val = m * p;

        /*
         * The multiplication is exact if:
         * 1. mantissa fits in 53 bits (always true for <= 19 digits)
         * 2. The result fits in 53 bits
         */
        if (mantissa < MAX_EXACT_MANTISSA && val < (double)MAX_EXACT_MANTISSA) {
            *result = negative ? -val : val;
            return true;
        }
    }

    /*
     * For negative exponents: we divide by power of 10.
     * This is trickier because division isn't exact, but for small mantissas
     * and small negative exponents, the result is often correct.
     *
     * We use a conservative check: if mantissa is small enough that
     * all 53 bits of precision are preserved after division.
     */
    if (exp10 < 0 && exp10 >= -MAX_EXACT_POW10) {
        /*
         * For negative exponents, use multiplication by reciprocal.
         * This is faster than division but may lose precision.
         *
         * However, if the mantissa has few significant digits relative to
         * the exponent magnitude, we can still get exact results.
         *
         * Conservative approach: only use this for very small mantissas
         * where we're confident the result is correct.
         *
         * A mantissa with <= 15 significant digits divided by 10^n where n <= 7
         * will typically give correct results.
         */
        if (mantissa < 1000000000000000ULL && exp10 >= -7) {
            double m = (double)mantissa;
            double p = EXACT_POWERS_OF_10[-exp10];
            double val = m / p;
            *result = negative ? -val : val;
            return true;
        }
    }

    return false;
}

/*
 * Parse a decimal number that the ultra-fast paths do not handle. Kept out of
 * line, because inlining it makes those paths slower.
 */
NOINLINE(static double parse_other_decimal(const char *p));

static double
parse_other_decimal(const char *p)
{
    uint64_t mantissa;
    int64_t exp10;
    bool negative;
    bool valid;
    bool too_many_digits;
    double result;

    parse_decimal(p, &mantissa, &exp10, &negative, &valid, &too_many_digits);

    if (too_many_digits) {
        return strtod_with_underscores(p, false);
    }

    if (!valid) {
        return strtod(p, NULL);
    }

    /* Try exact power-of-10 fast path (avoids 128-bit math) */
    if (try_exact_pow10_fast_path(mantissa, exp10, negative, &result)) {
        return result;
    }

    /* Try Eisel-Lemire for complex cases */
    if (eisel_lemire64(mantissa, exp10, negative, &result)) {
        return result;
    }

    /* Fall back to strtod */
    return strtod_with_underscores(p, false);
}

/*
 * Main parsing function using Eisel-Lemire algorithm.
 * Falls back to glibc strtod for edge cases.
 *
 * Optimizations over basic implementation:
 * 1. Ultra-fast path for small integers (no strlen, minimal parsing)
 * 2. Exact power-of-10 path for simple decimals (avoids 128-bit math)
 * 3. Removed strlen() - parse until null terminator
 * 4. Single whitespace skip (not duplicated)
 */
static double
fast_float_parse(const char *str)
{
    const char *p = str;
    double result;

    /* Skip leading whitespace */
    while (is_space(*p)) p++;

    /* Ultra-fast path for small integers (handles "5", "42", "-123", etc.) */
    if (try_small_integer_fast_path(p, &result)) {
        return result;
    }

    /* Ultra-fast path for simple decimals (handles "1.5", "9.99", "3.14", etc.) */
    if (try_simple_decimal_fast_path(p, &result)) {
        return result;
    }

    /* Handle special values - check without strlen */
    if (*p != '\0') {
        if ((*p == 'i' || *p == 'I') &&
            (p[1] == 'n' || p[1] == 'N') &&
            (p[2] == 'f' || p[2] == 'F')) {
            return INFINITY;
        }
        if ((*p == 'n' || *p == 'N') &&
            (p[1] == 'a' || p[1] == 'A') &&
            (p[2] == 'n' || p[2] == 'N')) {
            return NAN;
        }
        if (*p == '+' || *p == '-') {
            bool neg = (*p == '-');
            if ((p[1] == 'i' || p[1] == 'I') &&
                (p[2] == 'n' || p[2] == 'N') &&
                (p[3] == 'f' || p[3] == 'F')) {
                return neg ? -INFINITY : INFINITY;
            }
        }
    }

    /* Check for hex floats - fall back to strtod */
    {
        const char *hp = p;
        if (*hp == '+' || *hp == '-') hp++;
        if (hp[0] == '0' && (hp[1] == 'x' || hp[1] == 'X')) {
            return strtod_with_underscores(p, true);
        }
    }

    return parse_other_decimal(p);
}

/* ============================================================================
 * Ruby bindings
 * ============================================================================ */

static VALUE rb_mFastFloatLemire;

/*
 * Parse a string to a Float using the Eisel-Lemire algorithm.
 *
 * Lenient like String#to_f: parsing stops at the first character that cannot
 * continue the number, and a string that does not start with a number gives
 * 0.0. An underscore is allowed only between two digits. Unlike String#to_f,
 * hexadecimal numbers and strings that start with "inf" or "nan" (in any case)
 * are parsed too, and so is an exponent directly after the decimal point
 * ("1.e2"), which String#to_f ignores before Ruby 3.4.
 *
 * @param str [String] The string to parse, in an ASCII-compatible encoding
 * @return [Float] The parsed floating-point number
 * @raise [TypeError] If str is not a String
 * @raise [ArgumentError] If str contains a null byte
 *
 * @example
 *   FastFloatLemire.parse("3.141592653589793")  #=> 3.141592653589793
 *   FastFloatLemire.parse("1.5e10")             #=> 15000000000.0
 *   FastFloatLemire.parse("1_000.5 USD")        #=> 1000.5
 *   FastFloatLemire.parse("abc")                #=> 0.0
 */
static VALUE
rb_fast_float_parse(VALUE self, VALUE str)
{
    Check_Type(str, T_STRING);
    const char *cstr = StringValueCStr(str);
    double result = fast_float_parse(cstr);
    return DBL2NUM(result);
}

/*
 * Parse an array of strings to Floats.
 * More efficient than calling parse() repeatedly due to reduced method call overhead.
 * Each string is parsed by the same rules as in parse().
 *
 * @param array [Array<String>] The strings to parse
 * @return [Array<Float>] The parsed floating-point numbers
 * @raise [TypeError] If array is not an Array or an element is not a String
 * @raise [ArgumentError] If an element contains a null byte
 */
static VALUE
rb_fast_float_parse_array(VALUE self, VALUE array)
{
    Check_Type(array, T_ARRAY);
    long len = RARRAY_LEN(array);
    VALUE result = rb_ary_new2(len);

    for (long i = 0; i < len; i++) {
        VALUE str = rb_ary_entry(array, i);
        Check_Type(str, T_STRING);
        const char *cstr = StringValueCStr(str);
        double d = fast_float_parse(cstr);
        rb_ary_push(result, DBL2NUM(d));
    }

    return result;
}

void
Init_fast_float_lemire(void)
{
    rb_mFastFloatLemire = rb_define_module("FastFloatLemire");

    rb_define_singleton_method(rb_mFastFloatLemire, "parse", rb_fast_float_parse, 1);
    rb_define_singleton_method(rb_mFastFloatLemire, "parse_array", rb_fast_float_parse_array, 1);
}
