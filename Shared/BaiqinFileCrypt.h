#pragma once
//=====================================================================
// 文件对称加解密 —— 唯一配置区（单一数据源）
//---------------------------------------------------------------------
// 本头文件目前仅由 FileApi.dll 包含（真正执行加解密的地方）。
// 加密算法: AES-256-CBC（Windows BCrypt），密钥由下方口令经 SHA256
// 派生为 32 字节对称密钥；口令不写入 ini 配置、不写入文件头、不随
// 下载文件外发，编译进 FileApi.dll，外部工具无法据此解密。
//
// 文件头格式（密文文件，扩展名 .enc）:
//   [0..3]  魔数 BQ_CRYPT_MAGIC ("BQE1")
//   [4]     版本 BQ_CRYPT_VERSION
//   [5..20] IV（16 字节，每个文件随机生成，IV 非机密信息）
//   [21..]  AES-256-CBC 密文（PKCS7 填充）
//=====================================================================

// 魔数 4 字节
static const unsigned char BQ_CRYPT_MAGIC[4] = { 'B', 'Q', 'E', '1' };
// 格式版本
static const unsigned char BQ_CRYPT_VERSION = 1;
// IV 长度（AES 块大小）
static const unsigned int  BQ_CRYPT_IV_LEN  = 16;
// 密文文件后缀（小写，比较时大小写不敏感）
static const char          BQ_CRYPT_SUFFIX[] = ".enc";

// 对称密钥派生口令（固定内置；修改后需重编 FileApi.dll，旧密文将无法解密）
static const char BQ_CRYPT_PASSPHRASE[] =
    "BqL@n#2026!FileCrypt$K7xQw2vZ9mP4rT8yU3eN6aC1fH5jR0sW";
