// Files v1's own tools wrote (nova-secrets, sops 3.13.3 and age 1.3 as v1.0.80 builds them, tools/secrets), for the readers'
// tests. Every key and value here was made up for this file and is used nowhere else. An identity is kept as its 32 bytes
// and written out as age-keygen writes it by identity_text.
#pragma once

#include "nexus/vault/crypto.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::vault::testing {

// The key file age-keygen writes for these 32 bytes.
inline std::string key_file_text(const char* hex, bool pq) {
    std::vector<std::uint8_t> raw;
    (void)crypto::hex_decode(hex, raw);
    std::string id = crypto::bech32_encode(pq ? "age-secret-key-pq-" : "age-secret-key-", raw.data(), raw.size());
    for (char& c : id) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return "# created: 2026-12-24T19:19:01Z\n# public key: made up\n" + id + "\n";
}

// A login's store on a machine whose seat is "studio-a", post-quantum: `nova-secrets set` three times. Sealed to the
// seat's key, then to the recovery key.
inline constexpr const char* kStoreSeat = "studio-a";
inline constexpr const char* kStoreSeatKeyHex = "59371cd8f006b0b7dd5fb5f70a9b11447c0bbeef1abbed72f80e59ec36a237a7";
inline constexpr const char* kStoreRecoveryKeyHex = "fbb73d9811ac0f7e8048fe4be62783f19e5050f8b1d525b50be654f50958f9ce";
inline constexpr const char* kGardenToken = "made-up-garden-token-0001";
inline constexpr const char* kFencePassword = "made up: \"quoted\" # and = spaced";
inline const std::string& shed_key() {
    static const std::string s = "made-up-long-" + std::string(199, '0') + "7";
    return s;
}
inline constexpr const char* kStoreFile =
    "FENCE_PASSWORD: ENC[AES256_GCM,data:eyu9Gf0ApG5Z5cBYKU2etDEnas4mR/9/OEYgZ3O8/T0=,iv:zCe/YUK476KYWE+AXQzwsyHbf9sl7+FQQB55INLdW9Q=,tag:bc+/KkM/G3kpu+obCgVSkw==,type:str]\n"
    "GARDEN_TOKEN: ENC[AES256_GCM,data:ECJVgV4PNKxL4xe4yBP5OU0Ds7svr4frCg==,iv:r9GkxaWGjCWyWhkbvyDm1baABeh52Da6erCgmPTKzfs=,tag:a65yC4x8jpqTnUs+wGW4Wg==,type:str]\n"
    "SHED_KEY: ENC[AES256_GCM,data:EuPqxgSYn65cPr5muzeyp9kj1Dr+YPnDSi5Y8SDTh+6wxNCD5moAu3sHdCyrPD04+2wygfEmvFZxalZgf+XbcZt4Gz60EMygcmvk4a6PCJ+1dBjKiXSbuHAzzVywXQUZSnWgT26dUpx7n67CQJ1c3666gQ6dcJc3SlkOFHbazYbhymNW+Ig4gXqwVR34ZBT90ADYVcyUaA5bcj52fmjDgc5g3iMGctXgv42uIFl107ZOZcKdf65n84Qd/xykZ+kCvSGSaZO1oVPJp+ve8IYKegBK7MIw,iv:erM4WT7GtTeWf6M8ajfdJ8gZ4j5o/MbIe4ihQD189dk=,tag:XnNKd0gUUTkqVLP33WwSfg==,type:str]\n"
    "sops:\n"
    "    age:\n"
    "        - enc: |\n"
    "            -----BEGIN AGE ENCRYPTED FILE-----\n"
    "            YWdlLWVuY3J5cHRpb24ub3JnL3YxCi0+IG1sa2VtNzY4eDI1NTE5IEZlUUdsZDRl\n"
    "            SVdmeUNESW1tcW5UUXB0bFppYjlJQ2lUTDhWQ21VVS9laU5wVHNxbTc0c2Y4VG1Q\n"
    "            RkJuTUdPQUJoT1pDMU5mY1JvaW9lRDNXSGllRkFDblJrQkc3Vjc3RUVyc1R6ZVll\n"
    "            TWlZUXBNSTJ3TWc0RHA3Q3hxMkNZbkczM1dqWDJlcG4xcDN3MG9xci9WbTJrMVJy\n"
    "            RFNKSCtsUTMydEg0bU5La01oRlJlekwwdEkxeENVcnduR0VTelRzNEowUzgrRzE1\n"
    "            TXViZEpPNnRMMFRXRHlkUzZNakFYMFRsMTBOMUNTYjN5cnZlTkRQYjlhQUFrbzIz\n"
    "            SmRFZHEvVTFLWUpGS3FtWElTU3huckZyMGRhaG5vY2FxQTk2eHQzNlJDNVl6NkVP\n"
    "            V2FmK0NFVlZ3eEFnblhVaHZLdDV4RGxSK2FheXVmOFhnNG1ndUhlOWx1R3RpSTdI\n"
    "            WE5TWkZEVldFbUlSR1VIaFBXd1AwQmVudkhpT3d2T0NFbllWY08xcGNkWnY2d0Rt\n"
    "            NUxMUE9ZYmw3TDN0ZmZ6blJCOGR4YUd3RGZIdHNzR25ON2phUzdJUHhCYm9JWFlI\n"
    "            SXZoQlBqV3JHVDBUNGs3MDR3aTVoQVZURjdpbnRwTENET0Q2WjQrcStaeXF3enNO\n"
    "            NkZyWmF3VW1zUjk1cXhwZklZQjBlcDRMSytmcm1tZ1Y1Nmp3Y2tLRWxydU00dEJS\n"
    "            dHNLcU5qNVNSNGp6SGtxYW42eVBiVk85ZlFqQW9aNmZrZjJjRDliemhHbG04NVYy\n"
    "            ektzZnlIL2drTlBvTzRRQnVaMU9QWi90NDZjMWsrekxXd21OREhYVUtQREdUdEhs\n"
    "            NDZwYU9sLzgyWHZ2b3pZM1VoMjZLcGZDQzlGWG4rd0o1aTRPaVpGc1Y5S3Z1Z3Uy\n"
    "            RU82ZE96MXpzUEE1ZXFVdzRCRnJXU2ttVXViVm9aZmlNQS92Z05yclNGSTdxMklx\n"
    "            SFhGTE1ZRVd0N3IxZlZpT3lKSUl3S296Y1RXSmJnbVczVlhPTHlnLzZxRHNSYjZh\n"
    "            bDMvYkdVRXpsTnU3U0trRWZ1VWhrMnljTVE0RFdwa1VpclNpbGJTK2h5Z2xDVHp6\n"
    "            SkIzTkk2TGVtSkFjMnNxVGpqYyt2TVN4aUw3a3FLWjFVN1d4UGlObDZvZGo3NHVO\n"
    "            SDJsVFBrdVRvT1NqU25kN0ZxTTEvcEFCWFpFU21haFNTeDgxblJkY1dxQU5oZDVs\n"
    "            eC9SSnovcGRiUGtnZCtVSUhRb0FqYm5QUG02SEVOdkJ0UGJsa1Rpd2h3VVl1Ym5s\n"
    "            ZnNvbW9ESnY0bDltd1MwbHc2bTk4SCswdXhWbDZHRkdLRGkrMnlMRU44NVV3SHhV\n"
    "            TlJ5OEhxWEYzcE1HWkFsWDJ0TDNSUTVpakJueE85N0dPTVA3MWcrTCtVbHdpUlFn\n"
    "            QjFMZGxWdGF5aGU1STRZNy9CNXNNekdiRnBWcjk3TXdBa1NYS093MFVUNXFhd1VD\n"
    "            d2E0M3p5eHNOdFk2NWxweXJlcS9IYnZyMWNNUDZTSm5RTTNXYlVlaXc2Z0pNVm5u\n"
    "            bU03NzY3SXlJTFp1VTJsWWZJMERmbUtLWUVhRHlGUDdTUjJHaTh5TUlXWTJsQnow\n"
    "            clJvck10U052cHVhMmZhQ01yVFZmL3lLL2xxRS9NWVNMSDJ6SUZuV0FyNFRyTGk4\n"
    "            cWxBTGdud2tXdklmU0VtTXZta0oyRWllKzBqMFFDWEEyMUNPN1MrZG9Nc1ptbmk3\n"
    "            b1dTdXN1V1NSUDA1bFpEN2puMGtTeHUybHlYd0w2SW9PeXhja1BTaU5acDNvaE12\n"
    "            VEdvTzk1OEI3eklFclRkUDA1bUQ0TVV5T3hMMGo2cG16OU11R1p1cUhaQkQzc3Bz\n"
    "            dWlBRUhqUjN3c1FjUVFnK215eEtzSWkvWnJSN1d4MHJGdW1SZEFPNVd5Z2FRMk8w\n"
    "            Mlp6d0twUWZGeFdtWGplV2dQR3NrZWZtTVVxY2NkWTkxcjh6RHR2eXpISnJMZwpY\n"
    "            c3EvQ1dCOGxHcTErUUpyM2pySkJvSDZyR2FNQkh2WWUwMklaSVdhRCtFCi0tLSA5\n"
    "            UWNQN3B6TW5iYTFtTHU4MkcxNHdwSzVNeWE3emR6T28rRTdwRTFFWkR3CrlxAknK\n"
    "            6Hy/aa7b6Ow1RU8dshoqlSI5T0Oss6q6IVdpVHmtb2HYzP39BMWuUFmtZ5tnnZ0e\n"
    "            32Bh0FMZkDNd444=\n"
    "            -----END AGE ENCRYPTED FILE-----\n"
    "          recipient: age1pq1z32x5qqp4s6ykl0jtd29r2p6szrvs506vnv59fhd4dw90kt4qxsrkyz3v67q3gu3suguewgg796632xstf4pqnncxsj23zmfau9c7jfnpflnrfkp6lxjlv6c0ls37qn35dgzdgv8dqknmcmlnqfpenjzwdv0qm2l0qd084vlhtnz6rmq45cd570rxq3d3dcgveazyfdtrt9m03qm2qjg8eqa4djuzk3qwu0mvcfl0rxnk4u24ft5har42v8hqqxq2kdk5ye784ug3tcutre44jm57c5f2sdnr57tgs5e5a0990d576k2pzgggukxqgfct40hjmux4wc5skykqh2tursjhj99tzdrqzsep6af0mnthnwyd3slvdmu7gcdp46sa5z9h3r6wdp8dxurpp4neutr24gqps8rs5gkjkzxcq3fha9ua5pta7jmkuxq3szcvvgddep287pjcggfs2qu08uk9vz003a4tkvsw4qjqq23wkdrpq6fvjd802ryn7f24nkrgezwjvdaa95nhr22ejstwruqw5cvagysdkch3w5qy39uk3gy58y4jd86vqdz4v9nk7eje806z3l3dsv4ew4c0pqgkxtcjcmz8f9hxql594tz8fgvxvm5833hwl0rwyr6zsv0algq9es3d0x85fqekqx986rwjxep69depwvl898f42dvmx9lg0r2p7kxcjj32umssx9t4jm9vnuht3ph5uxhc0lcnzl7xgnpeekpn2grdu9lzd947gqhn3y3h55cpge386c8cp3d49rkg2w8z5ntufq4def35cf6u6k33adl873ck8zpr3qeh32chwxuuseu9m38mnpcqe9zr2yjfxff4c6xdwdnx3098hmzhg9k3qrpzkwt6kdzyjkxnruxxghhlvg4474nze9tyatsf6w7yhj3hvnmru954mvq6nyhp9utqq4ctfru64x9sna90wgt36ylndzjyc8q8zf9tstg2yg6x4a9k8xyafpujgc3pm442m0mhcv6q7v0549t3xp9d85ett0kfvzx8qyxnwcryxarn3e3wl85909wwnx4vjrun3pa5e6uhxdrftv4jan57krhh42s56tcdhk23v3zkua643rcxhyhs0cvam3k3whcj02ejyrc9tqeyua25cvshs768rrykjkpt5mrex6zdhtpglturjc4gazlpdxqzt9ndyysdpts0zrnff7s9gejw5nslva8x87mzqs0ye93tkg4fhgrql3t29dg4ng7kghleuteexy8l6n2pxuw2ha6fwqtaxcuzzzmnugnfhrd9dayhvacmxthl0d6aahj46ngr99qqs5g29n63y9zsauewyk7y6ah0vrm769vhu5uc6psymd9eznfh2t9ac65fn9ht3zx40qhpr79y2w6xszccugz4vuyn2zt8duc7yh3x4f6gcnmef8yq2fw3xkk2zx0a52dkxtmnekcg9n78p7jjdwm02ucwqsy96tf3dlerxk3vu2sautxj6rnaakfy0yupd4fz3tczu96q6se7rz3d3jmxhtyux2vufjcytwxplrtpytagm4qan9xgwnsehwrzy6up3j5k7542p7ueauf8pa5rqp2chwxkncvrqru2kq8z2krhlrm9vy0kf3nzkr5k3rgdxffqfatgujw0dsmsrzj3s9vcgq8cwe89yn5gx064xvv5sa85zynmnwjvc0tceph8gmhudecr3js2f05el9ywkv7lsj2uu5hn2q2luext9jexs00uc3vxaqrwag2vgt5ckcc5dad7fuphj6u5xgyuxaq3dlrhpnmc5f9lu6lyagguyhqj8wthxns6qjfraaej54je4hnjyg95dhpe4aluzeymnzt90z4xcvkxgy4e903enl6z5uf0xmwkxlh463w5d4nqytak320jq67e2ken2dvem29ghy72g20gauc\n"
    "        - enc: |\n"
    "            -----BEGIN AGE ENCRYPTED FILE-----\n"
    "            YWdlLWVuY3J5cHRpb24ub3JnL3YxCi0+IG1sa2VtNzY4eDI1NTE5IDE0cGF4Wjcz\n"
    "            bGlVK0Zlelo0YlozU3V5SnFnckJuQ29PS3NSdG12NnNveDlyY1ZjTXNUS3E3QmNK\n"
    "            VVdsMnhua3cyOGoycmJHQWpZb0hNM0tCRy9wN0dUL1Y0ZFpZUGZiYXhPb2gxcHEy\n"
    "            RmJtRnVwM29xS0w5RHA2S0RseU1YaXJYa3FjbVpSVXZMSXhqY0NrZWVLS0tJNUFo\n"
    "            eHVlRDJnc3hUeWhZRG5WajZVNWpEQXlpYU0xc3ZmNTU1Z0N4c0tkdGhVQzJidDZr\n"
    "            NHZlYXpZZnd2aFNxSW9HRHFZQ2c1a2tnM3dTRWt0Wkt3TTFkNC9CL05pYjlTM0dV\n"
    "            Y3lOeVlCRVRUakl5V0YyQ3I4VHJYaS84amo1YmtVN0lqZU5SK1pxTWNwWExBSEM2\n"
    "            c3NnTm15SHd5YVEwcU5VUDR3bXVsSlAxMTBrTzVLVFpEamhoT1NXSDNLQUc1RStm\n"
    "            OVZlU3g0SlE0K1hCMkJEWWtBZU95VGZWU1UxM09ycTZXcEEyYjN4QTFLbmJBZk1y\n"
    "            ZHluYU1LSFIvLzRNTzc1ai80TG9hc1pRbDAxUEpwK0Rzd3JkNjFNQlJQWEJlUWI5\n"
    "            bXZId3I5VWZuSDZKbDZZNFhGaHJuc1hqM3c3eTFGWkROS0NvaS82NHlsRUkydGh2\n"
    "            Z21SMHpjd1BFcUdIYjlkQ0F1RFFpeGxGOHFkYy9tMmhhUnlmeGw5Q0lONFlaWUgv\n"
    "            aDJrYjh6VEs1NE1FY2IyRGswWlBBRlYxS1FXWmU5cHRZUVpMQnNwcU1WTzdzcmQr\n"
    "            OTdpZGpQL0greWRhcVhFcDdYb2g0VnZEbk15aHhhbGdFTGIyNXkyL2U5d1V3a21L\n"
    "            TU9BZGZwVHJXU091bmxwNnpJU3ZVYytwWnQrUExINWFCTzhsNHk3WHQ3bkV6NGtK\n"
    "            K2UvRUE2T1JWNURGcFl0cWdNL01qQ1VMUndUNTRQa2dhbStaVXhVdmFjMEloQzhK\n"
    "            QWFjdnRrVmpVcGtKWFFRUi91eHJKWWpsa1pXTG9kS2EyQXdDbTBpM2YwSVBpWlYx\n"
    "            eHRrRjdmQWtqWXBDRFZDUWxqcWpIVko5cmVqMjk2Y0V2YXUrOTFVNU9wTm94QkNB\n"
    "            T1hJTmhlcWEwRFU2YXNLdFpNdmhWRmd5V1d2ck1veFNOaWNZVUdOSmpzUitqQnNH\n"
    "            bmJ2UEJhVTJrYngzZ1gzS2xSTTU0V0laZ2RyZU81dFZNVmtCa2R3bEdMVXp4NXZZ\n"
    "            a294ZnFGbU42M011WTJYOGszUXU4MWJVUXdzcmRNT0s3YUdtMmRlc1ZSNVZDMVNh\n"
    "            eE9IUzFhbzNyYTZHNjA3YXJRbWpONjZqMmwzS0hKYWI3bmN6eHpXcytTWHJWOFNW\n"
    "            VGRvL3IvTkRmRFVZcUdHZzdlR2RMb2VBVXNZdHRhRzRXYTRpR05VTjRnVFhVQWpW\n"
    "            ZFNhRTVCTE1VRkZkTUhIRWI3ZWh4czQrSWVvaGhsUWRsZERYQ2tSMnRqcTIzbC8y\n"
    "            UVNXS3EwTW1hWGV1SWg2bnhwUDVvb29FSEJRdUxtSkoyaHVoS2R6N0RObUlPL0Qw\n"
    "            SnZlRUhvMnUwQjdKZFpxR0x3dEp4Y3ViMGY2KzlBZHpuVVZML3pXbElxeCtoZTR3\n"
    "            RVh5cnI4eUFJOVF6QktPNWxLZzNBNjJTaGpWbUR2OFRINGRQd3Z3N2RrZ0QwZ1lF\n"
    "            MlBxMjNtMjY0akZ0TldnMlVjTzhFdEszYU9vMStuZUIrNEZSK3E0cVRFNDVPMU55\n"
    "            eDlYVnIzUCs5ZmZUcVM3eDZoQlViRWpFZ29wakdsd2E4dDE1OWNpRmFNMXdOZHQr\n"
    "            STUzOEQ0dkZQZVZLRHBCaGdVaEoxbVVybkJRT2g4SWpoVG5kZFpVcE55YldrN2hR\n"
    "            T1lXcGVnNCtmTWNQYk5rS2xKQnBodUgwQndiTEYvL1c3YithS0x5eW9EbEV4RUpQ\n"
    "            Y1V4SHhDU0l3dHl5TVpXZXJ2ZFVtYkVzdytMaktmeHMzOExIWm9RLzVldUVDdwp1\n"
    "            OVFvWFpOckk4S1FIQmxjZWN0TjVGV2VVTG81RmNCY2tucnN0dG50Ky80Ci0tLSBU\n"
    "            Qkx0b281Qkt1b1NocGN3TitFZGRzV3cyMDhGckZqU0RobFhCN0FWdTE4CkorztzX\n"
    "            dR/TmF257IH8lCFN5Wqv0KBBZK9J86247UknwJr8rn92KqufV7a26WTrd4nQl3OF\n"
    "            Wd4SgBXi9n3lYgM=\n"
    "            -----END AGE ENCRYPTED FILE-----\n"
    "          recipient: age1pq185sc7fs32ax5y5t5tvyu62uszke58h353qatv09239nqldp82j2velk6ck7mg206u2pc7g4wahgzz728xdkzce5z640rt3jsg3np0ctm329xhtx3fxg887u0w7dxc0u82g5lnf87nxgrqwq2w79vmk8p8muuckgzdv6m92c7nvzpjh5gvape2fprddgcezmahm7ykaccvelnxduqaz5se7pjhm6f3ulp22mn5fwushxdpewtxf4ypspyj2t40gx2kp85663zupjytr72fzce5cnrl255qqtgyy5tk78sjvz7g68ag2hxtks4l0dytl24pqclh3qzpzvf2azxzd3hfh3eywr0f23wx6am0uya7jk8duxyw4h2x3wtdrrnk6q5myv4e4tt3lac9p9nqky7tjujqfxtnq36w5kjjydh8887yyn2wg2zl6kset3e48pq55wrrensss68m28exp4verkh4ysgytrw66aprtmvc72dcxj09fals9ct5m2juuzkt3s3p99342xf0uyd6y9mywv8pg47yx9m6dj0qzryvgns2qe32j5jqgj9gzgme0qs9hqrassnywh40sjfuzvc54c5njzuf3a6xhr29xezsagvl7nvv83q2jht8f4wf2fcrxwhexyjpe7f4tyj8t57qfwud9fzfkjhfyg54a58rl34fwhpv78qmvu56pgntndxc29qf2qw0dnwcsp5823ysstjdpdljh6vsyhgc4uws2fgt3sexdetccgtxlpeg52e8mns6xlfsjx7cj7a32jrt7z5y6dhf6vqj9vz4sk9tzl6avd37y359v94j2zsjtqzknz2jqm3zu2z7w2gcrd5clc94gsa34vzw7cnw8ehsx6dw72l4ydc6f2g3cs3cehzpdyv8fy76dww2jqg63c84v9yrmtuhv5wxx066942s3ehcq6k3xkexhmxaqxs8wfq99y2yju507myx9p5z9se245zvyes7nrpvdqf98smcr828eal6tyedyl9s8hlh0402eev7gcwq7dr0g74y9tgqmehm3tcxkrn6ndhler9tcg4k0ujszvy28z46v5j8j3phv0mc6rmr8r2eysp4fmp0cukgfmehf9wssx489aljnrr8r4t94k5v6zdfyscl64vrujtc6ns49jdq8xjyh8s0rpzlwevcnjhc9s4njmjwe220wtw8tss2e9rsqx4gpl9y9w53y6383xtxryez46vqgkuqp66rvftawfhcj99g7qgypzgg4t8t2p9k2u8vvdq85d45sjrfvdgawfzpqccv2uhw5majhe3u9clrnylune2w8ng3gwrgdm75pg9vymvzmw2fcz8vu4qzjufgz883xcsspchhfyp9vy0ceqp6uxcwwt98ffkrmtr8khly2z7gwg4qyma6vkzmp0hkv03f9wjupzenxrp2728920upjkwfdelajykjw4h3x5h246skhms88djlj3lsvk82lfyrjqkt0u3v8yqg6h0zgjyjq4g2dwkdhs30p64rp40729ee32pmm9z8qndhpq9g63y94na4aq4vkz4vrnlc29fug9cxetrtfcxxuvhnv9qjcwt6yarzzu94lc5nuxrgucrsq0y830vxeze769tqt6hxv5s3zzu54pw7qznrascyv2kxtn7eq4gj9jehy33lz6sh2djfr5e50garr9fcwscnk2cjnxsch8fs3m7548m06r9cp3698hjp904x79p5w2vw5p6pecvyjajxsd2v2an8zz253g9e4ze4q0jpq39km20c7c7zfmc3ut22l4xrmzg5epy73766wsqtl296d55e90t937dqdfqxhp9n8ch5lu74405gsz9chucn4ae5nulsu7p7pnjer2qm5suudpswp9kgyhzrl42ukc3sp0x5zx409nlp8rctg6sdrcuz3fw53l5zckq6hv6\n"
    "    lastmodified: \"2026-12-24T19:19:01Z\"\n"
    "    mac: ENC[AES256_GCM,data:zfdv5eKZFmsJAY3rOk4eueurlklpEb5MLKrTIAnsBEWfQYUBKo1IbL0RJLv1hGkJEhUQ3gQnrJxCNsekSfU5PnFN1HpgmJX96xgdr1s/bAVDeduhytmNl2a9p4uf+X9G9sSGHMYmBYFhfLeHirle/gibP3VkEzZY5Zfr0Y+hNYM=,iv:416YooNG792VcnuSshqlun4U8KUvIowhi/NMOG6cvB4=,tag:Ix6pFJP3v9tzf80UuuKlmg==,type:str]\n"
    "    unencrypted_suffix: _unencrypted\n"
    "    version: 3.13.3\n";

// The same, classic (`sops encrypt --age`), one value.
inline constexpr const char* kClassicKeyHex = "b7cde8cc3f51d3349f285c36cf1800a8f529c23908a6077d5062e487d2b5f202";
inline constexpr const char* kBeanToken = "made-up-bean-token-0002";
inline constexpr const char* kClassicFile =
    "BEAN_TOKEN: ENC[AES256_GCM,data:DDYM12Lteby1+tWVDxyE+YvqqSyX66w=,iv:v7YN1WLgKNedEoMtPn3Mq6Y3Hg9gDY2BBNfVpE6X+SA=,tag:UorEdUqUWb0+gDfB6voUVg==,type:str]\n"
    "sops:\n"
    "    age:\n"
    "        - enc: |\n"
    "            -----BEGIN AGE ENCRYPTED FILE-----\n"
    "            YWdlLWVuY3J5cHRpb24ub3JnL3YxCi0+IFgyNTUxOSBUVUc4Z09TbExFUFRaRWsw\n"
    "            cTQySUVRZVVkbjZVMS9wL0swTW10ODl5cVNrClRzWlIzNzJwRTlpMklZS04yaGJF\n"
    "            ZTVEd05vRmpSSlZib2lhRUgzY3VpdDQKLS0tIFlvcy9WUHJMdG9XQ1FTK1hmOW9R\n"
    "            elhweElpNTZSMkNWT3NDdlg4UjUyODgKcOI1d7ZTJQPZjOnfW3bgkyrbWq6mHPHx\n"
    "            XyejKZrA/mlEczjBmFb0J3rBESQi4PI1AXyylTOId9Jv2nCE5bGHRw==\n"
    "            -----END AGE ENCRYPTED FILE-----\n"
    "          recipient: age1h5m8pml3jalnd02rj3pm9zc79xyym95x2ej6kqay852lp9wk3yaqz4r43d\n"
    "    lastmodified: \"2026-12-24T19:19:01Z\"\n"
    "    mac: ENC[AES256_GCM,data:sfVMQ+FCxrycHIswbqz+r72jZDdYju+KPUS+6l5zI3BsNjoLsCJweZ48a8J8QFeKtEVIFTKfp6Jx7phOtGf5GF5pRx2OqYCEB8Pq+DqoL91v3DzGGumv2beklpcwFNCNmc5xd6GR+CAycWQF2UtH1lZvUifBHLIjs2FxgQ2FX14=,iv:gZHnQSjBD4N3bPbjOmUugXJouTwRlKJXmHuHasjstjw=,tag:GSxuoYwqNfQi3SXZvhMPtQ==,type:str]\n"
    "    unencrypted_suffix: _unencrypted\n"
    "    version: 3.13.3\n";

// Another classic store: the same name with another value, and a name of its own.
inline constexpr const char* kOtherKeyHex = "1aed1c299eae66372a281c32a375583bd9b35cb61651da80b158d33307315626";
inline constexpr const char* kOtherBeanToken = "made-up-other-bean-token-0003";
inline constexpr const char* kPeaToken = "made-up-pea-token-0004";
inline constexpr const char* kMailboxPassword = "made-up-mailbox-password-0011";  // MOX_BIRCH, in kOtherFile
// Sealed to kOtherKeyHex too: a bot's token and the mailbox password.
inline constexpr const char* kBotToken = "made-up-bot-token-0012";  // DISCORD_BIRCH
inline constexpr const char* kBotFile =
    "DISCORD_BIRCH: ENC[AES256_GCM,data:Y8mWae6qj90mTv8VLqbznxx5XqIypg==,iv:cli6CapuVcGQEN/fd4ck1yZ4fswB8VC+pkrlm3izECM=,tag:t/65xKCundK8IGFcFEArTA==,type:str]\n"
    "MOX_BIRCH: ENC[AES256_GCM,data:+w8uEcCZuARzZ09VKgepnhHCjnQcoKzIz/4lP1o=,iv:tyGJZuMW8hEJ5eSRrq9IpzPtjuicmsLHrzNoAmamfsc=,tag:pc35/0x1oKAMn9GTawYKCw==,type:str]\n"
    "sops:\n"
    "    age:\n"
    "        - enc: |\n"
    "            -----BEGIN AGE ENCRYPTED FILE-----\n"
    "            YWdlLWVuY3J5cHRpb24ub3JnL3YxCi0+IFgyNTUxOSB5eFJjdUhkeVZETHZhNU5E\n"
    "            VVBHekVtOE84SnFyTVc5OGJacFRHbVpXNUZnCmVESlFJM3pNWk5qc3JOcmE1cXNY\n"
    "            ZDVaNWRaTEVBNWFyM0d3UEUyQjc5MEUKLS0tIFRZWDBYUXhLTHpWS0VlaG9CNXJy\n"
    "            TFBZY3VlUHR4V0VKK2U5WEh0bmE2S1EK3RNYQ1YVKGMAIwViPXEimysJ9W0wiiCA\n"
    "            2CvACDEMv6sKyEqZfkEs7I2wj3Zh4vrtKJGj5K9ZxPg4fCwV9/HPBw==\n"
    "            -----END AGE ENCRYPTED FILE-----\n"
    "          recipient: age1zn4z9xjugl9j6uexa3gqjeyw04s5vn23swhtq2nwyzdvpcex4pms50sj3j\n"
    "    lastmodified: \"2026-12-24T20:42:22Z\"\n"
    "    mac: ENC[AES256_GCM,data:dfczFxQYlNw8+rnaYxuObAPLT5OH6IGZQssk/U6fjD4e7Xko8oNIxYkWBHTFM6ZFYD+Y2xxe9ElzWqWcNkakukGEb90ycfxBB4YiAEvz/VzD2jpXC/za87sAfx/Uk7cU2ZrfLsQRRPaMnwx7HVuvv9VjjR0rIEHs5jW0g2AMDnY=,iv:DwmW3mUIjgeS55ZXrqWipnj9ai/y+zuThkzVhXnM2gA=,tag:e3P5yvG5zBiX3afJE2F8sQ==,type:str]\n"
    "    unencrypted_suffix: _unencrypted\n"
    "    version: 3.13.3\n";
inline constexpr const char* kOtherFile =
    "BEAN_TOKEN: ENC[AES256_GCM,data:EnhV0LV2ps957TX3fUGc8bk6NOzFH2w7eZ9JYmA=,iv:h0Zo6siLamuuRayYXlBffBzDR+1rjaxd4dVs5Xcz+q0=,tag:4XcCVd23b5akgYwkYc/tHA==,type:str]\n"
    "MOX_BIRCH: ENC[AES256_GCM,data:L8nr6sX+B8rjlBswGAgI5+J6PS6TkDOw0x6Koes=,iv:2OtWFmUyt19+1eBax18ITg2r3NATL5d9B8O8dzBrzKw=,tag:gs6Ll/cRAHcxtEImKcApGw==,type:str]\n"
    "PEA_TOKEN: ENC[AES256_GCM,data:JNfzlrSrQPSV6Rvq5rVE0wKo9NIdPw==,iv:rpNq3MSzo8VZPYlzzfF2C3veJI3g84FXEFJWc2RSyR4=,tag:Qh8SIBkH848fjkcaEDmfzQ==,type:str]\n"
    "sops:\n"
    "    age:\n"
    "        - enc: |\n"
    "            -----BEGIN AGE ENCRYPTED FILE-----\n"
    "            YWdlLWVuY3J5cHRpb24ub3JnL3YxCi0+IFgyNTUxOSBQU1RSS2JtSXlta2dUV0Fm\n"
    "            KzV4Z1JRMk8zcWlFeHhwcTNiWjdZYUV5bTJzCjJjdDBobmxldTBvQjEvT21nejht\n"
    "            cHh1UUFWYVAyMWxJbVREVW9YNDlwWkEKLS0tIDlFdUFXZVdxeStOaVNicXNCYWhw\n"
    "            WW4reFBBai94RU5jZWNGN0tpdjlDdHMKaGNpOnE4gp/YblekVNVPqfPdRIBTCpfY\n"
    "            TcStK/uleYo8dogpWxqTs80VMXy7asUCXp/RnLU7radoH5Tt2k9ZFg==\n"
    "            -----END AGE ENCRYPTED FILE-----\n"
    "          recipient: age1zn4z9xjugl9j6uexa3gqjeyw04s5vn23swhtq2nwyzdvpcex4pms50sj3j\n"
    "    lastmodified: \"2026-12-24T20:28:30Z\"\n"
    "    mac: ENC[AES256_GCM,data:o0SM7TjGVNyP1jJdMWGNwCma5OPCdmdDLmCvHshyvq5uiyjpF0io3+udqVeMRGyUYoXziMaNBU8KyPZI/JrlyBv5aH/49+CBrx0Imqeg47KlKKBXqrsM9UxnBfSEGkkCtgU1Xwnt/uNuejKDxqDQAFc4ZJBEk6o9FiXXF7gOJ70=,iv:ULbrw69JbFBiofP8IVZg2+uP93QnTUXsjbojlKlVkJs=,tag:D/GbsZR0Lbw7b2QzMYBEjw==,type:str]\n"
    "    unencrypted_suffix: _unencrypted\n"
    "    version: 3.13.3\n";

// An account's directory as v1.0.80's own sign-in helper leaves it: written by src/server/nexus-claude-auth keep_sign_in, run
// on a made-up grant. The journal beside the sign-in is there at rest (its phase "guard"), after every sign-in and renewal.
// Beside these two: .verified-claude-renew/config/.credentials.json ("{}") and an empty verified-claude.lock, all 0600.
inline constexpr const char* kVerifiedSignIn =
    R"({"version":1,"email":"casey@mail.example","credential":{"accessToken":"made-up-access-0006","refreshToken":"made-up-refresh-0007","expiresAt":1890000000000,"scopes":["user:inference","user:profile"],"subscriptionType":"max"},"obtainedAt":1790000000000})";
inline constexpr const char* kVerifiedJournalAtRest =
    R"({"version":2,"sha256":"559c9bc45d68a7df5cd674fba231af198371df962c2d2fe6237a54c9a37eca60","phase":"guard"})";

}  // namespace nexus::app::vault::testing
