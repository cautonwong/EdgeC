# 国密软 HSM（SM2/SM3/SM4）

状态：已实现（2027-01-02）。实现文件：`infra/crypto/include/edge_gm_soft_hsm.h`、
`infra/crypto/src/edge_gm_soft_hsm.c`；测试：`tests/test_crypto_soft_hsm.c`。

## 1. 定位与与 CRYPTO_PORT 的关系

`docs/design/CRYPTO_PORT.md` 决定 `foundation/include/hal_crypto.h` 是唯一密码学端口，
不新增第二个 raw-key 抽象。但国密软 HSM 的核心约束是**密钥不出槽位边界**：调用方只能
按槽位号做签名/加解密，不能拿到 SM2 私钥或 SM4 密钥。这与 `crypto_ops_t` 的 raw-key
方法冲突，因此拆成两层：

- `hal_crypto.h` 只扩展摘要能力：`crypto_hash_algo_t` 末尾新增 `CRYPTO_HASH_SM3`，
  `crypto_cap_t` 新增 `CRYPTO_CAP_SM3 = 1 << 10`。`infra/crypto/src/edge_crypto_openssl.c`
  的 `openssl_digest()` 支持 SM3，`openssl_get_capabilities()` 如实报告
  `AES_GCM | MD5 | SHA | SM3 | ED25519`（SM3 仅在 `EVP_sm3()` 非空时报出）。
  不把 SM2/SM4 能力位塞进 hal：OpenSSL 后端 ops 表并不实现它们，广告即撒谎。
- SM2/SM4 只经 `edge_gm_soft_hsm.h` 的槽位式 API。`edge_gm_hsm_ops_t` 是 HSM 后端端口
  （函数指针镜像全部槽位操作，首参 `void *ctx`）；未来 SPI HSM 驱动实现同一张表即可
  替换软实现，上层不需要改调用方式。

## 2. 槽位模型与生命周期

- 固定 8 个槽位（`EDGE_GM_SOFT_HSM_SLOTS`），每个槽位要么为空，要么存放一对 SM2
  密钥（32 字节私钥标量 + 65 字节未压缩公钥），要么存放一个 16 字节 SM4 密钥。
- 状态放在调用方提供、`max_align_t` 对齐的 `edge_gm_soft_hsm_storage_t`（4096 字节）内；
  `edge_gm_soft_hsm_create_in()` 先清零整块存储再放置不透明句柄，模块本身不调用
  malloc/calloc/realloc/strdup（OpenSSL EVP/provider 内部对象会分配，逐次操作后释放）。
- 已占用槽位禁止覆盖：`edge_gm_sm2_generate()`、`edge_gm_sm2_import_private()`、
  `edge_gm_sm4_generate_key()`、`edge_gm_sm4_import_key()` 在占用槽上返回
  `EDGE_GM_ERR_SLOT`；须先调用 `edge_gm_slot_destroy()` 清零槽位。
- 每次操作校验句柄 magic；`edge_gm_soft_hsm_destroy()` 用 `edge_secure_zero()` 清零整个
  4096 字节 storage；对 NULL、重复 destroy 安全；销毁后所有操作返回错误。
- 没有导出 SM2 私钥或 SM4 密钥的 API。`edge_gm_sm2_import_private()` 与
  `edge_gm_sm4_import_key()` 是 provisioning 边界（密钥只进不出）；内部临时私钥/密钥
  副本用 `edge_secure_zero()` 清零。
- SM2 导入校验 `0 < d < n`（n 为 SM2 曲线阶），非法标量不占槽；公钥由 OpenSSL EC
  `EC_POINT_mul` 派生并以未压缩点 `04||X||Y` 存储/导出。验证对端公钥时检查前缀与
  `EC_POINT_is_on_curve`，非法点 fail-closed。

## 3. 算法实现细节（全部走 OpenSSL EVP，不自研原语）

- **SM3**：`EVP_sm3()`；独立函数 `edge_gm_sm3()`，以及 hal 端
  `hash_calculate/hash_init/hash_update/hash_finish` 的 `CRYPTO_HASH_SM3` 路径。
- **SM2**：`EVP_PKEY_CTX_new_from_name(NULL, "SM2", NULL)` + `EVP_PKEY_keygen` /
  `EVP_PKEY_fromdata`；签名与验签走 `EVP_DigestSign/Verify` + `EVP_sm3()`，签名输出为
  DER 编码。默认 user ID 为 `"1234567812345678"`（`EDGE_GM_SM2_DEFAULT_USER_ID`，GB/T
  32918 默认值），每次都显式 `EVP_PKEY_CTX_set1_id()`。签名先落栈缓冲再拷贝；缓冲区
  不足时返回 `EDGE_GM_ERR_INVALID` 并在 `*sig_len` 报告 `EDGE_GM_SM2_SIGNATURE_MAX_LEN`
  （DER 长度逐签名变化，按最大值备缓冲）。
- **SM4-CBC**：`EVP_CIPHER_fetch(NULL, "SM4-CBC", NULL)`，PKCS#7 padding（EVP 默认），
  支持 `in == out` 原地操作。加密容量不足时报告所需长度；解密失败（坏 padding、长度
  非块整数倍/截断、空输入）返回错误并清零可访问输出（fail-closed）。
- **SM4-GCM**：固定 12 字节 IV、16 字节 tag，`EVP_CIPHER_fetch(NULL, "SM4-GCM", NULL)`
  运行时探测。本机 OpenSSL 3.0.13 提供 SM2/SM3/SM4-ECB/CBC/CFB/OFB/CTR 但**没有
  SM4-GCM**；探测失败返回 `EDGE_GM_ERR_UNSUPPORTED`，能力位不广告 `EDGE_GM_CAP_SM4_GCM`，
  绝不回落 CBC/CTR 冒充。若运行环境提供 SM4-GCM，则加解密往返可用，tag 校验失败返回
  `EDGE_GM_ERR_CRYPTO` 并清零输出。
- 所有入参 fail-closed：NULL、`len > INT_MAX`（传给 EVP 的 int 长度前拒绝）、槽号越界
  （`>= 8` 或空槽/类型不符）均明确返回错误；`edge_gm_soft_hsm_capabilities()` 动态探测
  SM2/SM3/SM4-CBC/SM4-GCM 实际可用性。

## 4. 关键接口

```c
edge_gm_soft_hsm_t *edge_gm_soft_hsm_create_in(edge_gm_soft_hsm_storage_t *storage);
void edge_gm_soft_hsm_destroy(edge_gm_soft_hsm_t *hsm);
uint32_t edge_gm_soft_hsm_capabilities(const edge_gm_soft_hsm_t *hsm);

int edge_gm_sm2_generate(edge_gm_soft_hsm_t *hsm, unsigned slot);
int edge_gm_sm2_import_private(edge_gm_soft_hsm_t *hsm, unsigned slot,
                               const uint8_t priv[32]);
int edge_gm_sm2_export_public(const edge_gm_soft_hsm_t *hsm, unsigned slot, uint8_t out[65]);
int edge_gm_sm2_sign(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t *msg, size_t len,
                     uint8_t *sig_out, size_t *sig_len);
int edge_gm_sm2_verify(const edge_gm_soft_hsm_t *hsm, const uint8_t pub[65], const uint8_t *msg,
                       size_t len, const uint8_t *sig, size_t sig_len);

int edge_gm_sm4_generate_key(edge_gm_soft_hsm_t *hsm, unsigned slot);
int edge_gm_sm4_import_key(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t key[16]);
int edge_gm_slot_destroy(edge_gm_soft_hsm_t *hsm, unsigned slot);
int edge_gm_sm3(const uint8_t *msg, size_t len, uint8_t out[32]);
int edge_gm_sm4_cbc_encrypt(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t iv[16],
                            const uint8_t *in, size_t len, uint8_t *out, size_t *out_len);
int edge_gm_sm4_cbc_decrypt(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t iv[16],
                            const uint8_t *in, size_t len, uint8_t *out, size_t *out_len);
int edge_gm_sm4_gcm_encrypt(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t iv[12],
                            const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
                            uint8_t *out, uint8_t tag[16]);
int edge_gm_sm4_gcm_decrypt(edge_gm_soft_hsm_t *hsm, unsigned slot, const uint8_t iv[12],
                            const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
                            uint8_t *out, const uint8_t tag[16]);

typedef struct { /* 函数指针镜像, 首参 void *ctx */ } edge_gm_hsm_ops_t;
int edge_gm_soft_hsm_ops(edge_gm_soft_hsm_t *hsm, edge_gm_hsm_ops_t *ops, void **ctx);
```

错误码：`EDGE_GM_OK=0`、`EDGE_GM_ERR_INVALID=-1`、`EDGE_GM_ERR_UNSUPPORTED=-2`、
`EDGE_GM_ERR_CRYPTO=-3`、`EDGE_GM_ERR_SLOT=-4`（槽号越界/空槽/类型错/已占用）。
能力位：`EDGE_GM_CAP_SM2`、`EDGE_GM_CAP_SM3`、`EDGE_GM_CAP_SM4_CBC`、`EDGE_GM_CAP_SM4_GCM`。

## 5. SPI HSM 挂接点

`edge_gm_soft_hsm_ops()` 填写的 `edge_gm_hsm_ops_t` 与 `edge_gm_soft_hsm_t` 句柄解耦：
表内函数首参为 `void *ctx`，软实现把 `ctx` 指向自身句柄。未来 SPI HSM 驱动实现同一张表，
构造自己的 `ctx`（设备句柄/传输），上层通过 `edge_gm_hsm_ops_t` 调度即可切换硬件后端。
本仓库当前只提供软实现；硬件后端的能力探测、槽位持久化与认证状态属于后续工作。

## 6. 合规免责声明

- 这是**软件实现**，不构成商用密码产品认证，也不代表任何等保测评结论。
- 密钥明文保存在进程内存的 storage 中；不能防御主机被攻破、core dump、换页等风险。
- 不承诺侧信道/故障注入防护；需要合规硬件保护时不能以本实现替代经认证的硬件 HSM。
- 正式合规部署应以认证硬件 HSM / 密码模块为准，本实现仅用于功能集成与测试。

## 7. 验证

`tests/test_crypto_soft_hsm.c`（cmocka，注册于 `tests/suites/core.cmake`）覆盖：

- SM3 标准向量（`"abc"` 与空串，GB/T 32905-2016），以及经 hal_crypto 的
  `hash_calculate(CRYPTO_HASH_SM3)` 与能力位。
- SM4-CBC 首块标准向量（GB/T 32907-2016，IV=0）与 PKCS#7 往返、原地加解密。
- SM2 导入 d=1 导出公钥等于生成元 G（GM/T 0003），generate/import 两条路签名验签，
  自构造四遥遥测帧签验、逐字节翻转消息/签名、错公钥/截断签名失败。
- 负向：NULL/越界/空槽/错类型/占用覆盖、`d=0`/`d=n` 拒收且槽保持为空、坏 padding
  与截断密文失败且输出清零、destroy 后 storage 全零与重复 destroy、GCM 缺失时
  `EDGE_GM_ERR_UNSUPPORTED` 且能力位无 GCM（支持时按条件分支测往返与 tag 篡改失败）、
  ops 表路径。
