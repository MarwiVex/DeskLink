#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>

#include "transfer/wic_png.h"
#include "transfer/file_transfer.h"
#include "common/win_utils.h"
#include "crypto/crypto_engine.h"
#include "protocol/serializer.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "CHECK failed: " #expr " at " << __FILE__ << ":" << __LINE__ << "\n"; return 1; } } while (0)

namespace {
struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(std::filesystem::path d) : dir(std::move(d)) {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};
} // namespace

int main() {
    using namespace desklink;
    namespace fs = std::filesystem;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CHECK(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE);

    // Construct a 4x4 32-bit BGRA bottom-up BITMAPV5HEADER DIB with distinct alpha values
    constexpr int W = 4;
    constexpr int H = 4;
    std::vector<uint8_t> dib(sizeof(BITMAPV5HEADER) + W * H * 4, 0);
    auto* hdr = reinterpret_cast<BITMAPV5HEADER*>(dib.data());
    hdr->bV5Size = sizeof(BITMAPV5HEADER);
    hdr->bV5Width = W;
    hdr->bV5Height = H;
    hdr->bV5Planes = 1;
    hdr->bV5BitCount = 32;
    hdr->bV5Compression = BI_RGB;
    hdr->bV5SizeImage = W * H * 4;

    uint8_t* px = dib.data() + sizeof(BITMAPV5HEADER);
    for (int i = 0; i < W * H; ++i) {
        px[i * 4 + 0] = static_cast<uint8_t>(10 + i * 10); // B
        px[i * 4 + 1] = static_cast<uint8_t>(20 + i * 8);  // G
        px[i * 4 + 2] = static_cast<uint8_t>(30 + i * 5);  // R
        px[i * 4 + 3] = (i % 3 == 0) ? 0x00 : ((i % 3 == 1) ? 0x80 : 0xFF); // Alpha
    }

    // 1. Encode DIBV5 -> lossless PNG
    std::vector<uint8_t> png;
    CHECK(wic_dib_to_png(dib.data(), dib.size(), png));
    CHECK(png.size() > 16);
    CHECK(png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');

    // 2. Decode PNG -> BITMAPV5HEADER DIBV5 & verify dimensions + 32-bit alpha preserved
    std::vector<uint8_t> out_dib;
    CHECK(wic_png_to_dibv5(png.data(), png.size(), out_dib));
    CHECK(out_dib.size() == sizeof(BITMAPV5HEADER) + W * H * 4);

    const auto* out_hdr = reinterpret_cast<const BITMAPV5HEADER*>(out_dib.data());
    CHECK(out_hdr->bV5Width == W);
    CHECK(out_hdr->bV5Height == H);
    CHECK(out_hdr->bV5BitCount == 32);

    const uint8_t* out_px = out_dib.data() + sizeof(BITMAPV5HEADER);
    for (int i = 0; i < W * H; ++i) {
        CHECK(out_px[i * 4 + 3] == px[i * 4 + 3]);
    }

    // 3. Test BITMAPINFOHEADER + BI_BITFIELDS + biClrUsed color table offset handling
    {
        constexpr uint32_t clr_used = 2;
        const size_t offset = sizeof(BITMAPINFOHEADER) + 3 * sizeof(DWORD) + clr_used * sizeof(RGBQUAD);
        std::vector<uint8_t> bf_dib(offset + W * H * 4, 0);
        auto* bih = reinterpret_cast<BITMAPINFOHEADER*>(bf_dib.data());
        bih->biSize = sizeof(BITMAPINFOHEADER);
        bih->biWidth = W;
        bih->biHeight = H;
        bih->biPlanes = 1;
        bih->biBitCount = 32;
        bih->biCompression = BI_BITFIELDS;
        bih->biClrUsed = clr_used;
        bih->biSizeImage = W * H * 4;

        DWORD masks[3] = {0x00FF0000U, 0x0000FF00U, 0x000000FFU};
        std::memcpy(bf_dib.data() + sizeof(BITMAPINFOHEADER), masks, sizeof(masks));
        std::memcpy(bf_dib.data() + offset, px, W * H * 4);

        std::vector<uint8_t> bf_png;
        CHECK(wic_dib_to_png(bf_dib.data(), bf_dib.size(), bf_png));
        CHECK(bf_png.size() > 16);
    }

    // 4. FileTransferManager tests: streaming SHA-256 verification, sanitization, collision, cancel
    {
        TempDirGuard guard(fs::temp_directory_path() / L"desklink_ft_hardening_test");
        const fs::path dl_dir = guard.dir / L"dl_ñ";

        TransferSettings ts;
        ts.download_dir = wide_to_utf8(dl_dir.wstring());
        ts.confirm_large_transfers = false;
        ts.confirm_threshold_mb = 50;

        std::vector<std::vector<uint8_t>> sent_frames;
        std::vector<std::string> received_paths;
        FileTransferManager ft;
        ft.init(
            ts,
            [&](const PeerId& /*target*/, const std::vector<uint8_t>& frame) {
                sent_frames.push_back(frame);
                return true;
            },
            [&](const PeerId& /*from*/, const std::vector<std::string>& saved, bool /*dnd*/) {
                received_paths.insert(received_paths.end(), saved.begin(), saved.end());
            });

        const PeerId peer = "0123456789abcdef";

        auto send_simulated_file = [&](uint64_t id,
                                       const std::string& offer_name,
                                       const std::vector<uint8_t>& data,
                                       const std::array<uint8_t, 32>& sha,
                                       size_t chunk_sz) {
            FileOfferMsg offer;
            offer.transfer_id = id;
            offer.filename = offer_name;
            offer.total_bytes = data.size();
            offer.is_drag_drop = false;
            offer.sha256 = sha;
            ft.on_bulk_message(peer, MsgType::FileOffer, serialize(offer));

            for (size_t off = 0; off < data.size(); off += chunk_sz) {
                const size_t n = std::min(chunk_sz, data.size() - off);
                FileChunkMsg ch;
                ch.transfer_id = id;
                ch.offset = off;
                ch.data.assign(data.begin() + static_cast<std::ptrdiff_t>(off),
                               data.begin() + static_cast<std::ptrdiff_t>(off + n));
                ft.on_bulk_message(peer, MsgType::FileChunk, serialize(ch));
            }

            FileCompleteMsg done;
            done.transfer_id = id;
            done.ok = true;
            ft.on_bulk_message(peer, MsgType::FileComplete, serialize(done));
        };

        // 4a. Multi-chunk (>1 MB) valid SHA-256 verification
        {
            std::vector<uint8_t> payload(1536 * 1024 + 123);
            for (size_t i = 0; i < payload.size(); ++i) {
                payload[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
            }
            const auto valid_sha = CryptoEngine::sha256(payload.data(), payload.size());
            send_simulated_file(1, "big_tést_α.bin", payload, valid_sha, 256 * 1024);

            CHECK(received_paths.size() == 1);
            const fs::path saved(utf8_to_wide(received_paths.back()));
            CHECK(fs::exists(saved));
            CHECK(fs::file_size(saved) == payload.size());

            std::ifstream ifs(saved, std::ios::binary);
            std::vector<uint8_t> read_back(payload.size());
            ifs.read(reinterpret_cast<char*>(read_back.data()), static_cast<std::streamsize>(read_back.size()));
            CHECK(ifs.good() && read_back == payload);
        }

        // 4b. Tampered SHA-256 must fail, delete partial file, and NOT emit on_received_
        {
            const std::vector<uint8_t> payload = {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'};
            auto bad_sha = CryptoEngine::sha256(payload.data(), payload.size());
            bad_sha[0] ^= 0x01;

            const size_t before_cnt = received_paths.size();
            send_simulated_file(2, "tampered.txt", payload, bad_sha, 4);

            CHECK(received_paths.size() == before_cnt);
            CHECK(!fs::exists(dl_dir / L"tampered.txt"));

            bool found_failed = false;
            for (const auto& item : ft.transfers()) {
                if (item.transfer_id == 2 && item.status == TransferStatus::Failed) {
                    found_failed = true;
                }
            }
            CHECK(found_failed);
        }

        // 4c. Strict Windows filename sanitization (reserved names & path traversal & invalid chars)
        {
            const std::vector<uint8_t> tiny_data = {'o', 'k'};
            const auto sha = CryptoEngine::sha256(tiny_data.data(), tiny_data.size());
            const std::vector<std::string> nasty_names = {
                "CON",
                "con.txt",
                "PRN.log",
                "AUX",
                "NUL",
                "COM1",
                "lpt9.dat",
                "../../evil<name>:1|2?3*4.txt",
                "C:\\Windows\\System32\\bad:file.txt"
            };
            uint64_t tid = 10;
            for (const auto& name : nasty_names) {
                const size_t prev = received_paths.size();
                send_simulated_file(tid++, name, tiny_data, sha, 16);
                CHECK(received_paths.size() == prev + 1);
                const fs::path saved(utf8_to_wide(received_paths.back()));
                CHECK(saved.parent_path() == dl_dir);
                CHECK(fs::exists(saved));
                const std::string fname = wide_to_utf8(saved.filename().wstring());
                CHECK(fname.find_first_of("<>:\"/\\|?*") == std::string::npos);
            }
        }

        // 4d. Auto-rename on collision ("dup.txt" -> "dup (1).txt")
        {
            const std::vector<uint8_t> d1 = {'A', 'A'};
            const std::vector<uint8_t> d2 = {'B', 'B', 'B'};
            send_simulated_file(100, "dup.txt", d1, CryptoEngine::sha256(d1.data(), d1.size()), 16);
            send_simulated_file(101, "dup.txt", d2, CryptoEngine::sha256(d2.data(), d2.size()), 16);

            CHECK(fs::exists(dl_dir / L"dup.txt"));
            CHECK(fs::exists(dl_dir / L"dup (1).txt"));
            CHECK(fs::file_size(dl_dir / L"dup.txt") == 2);
            CHECK(fs::file_size(dl_dir / L"dup (1).txt") == 3);
        }

        // 4e. cancel_transfer on PendingApproval incoming offer
        {
            TransferSettings confirm_ts = ts;
            confirm_ts.confirm_large_transfers = true;
            confirm_ts.confirm_threshold_mb = 0;
            ft.update_settings(confirm_ts);

            sent_frames.clear();
            FileOfferMsg offer;
            offer.transfer_id = 200;
            offer.filename = "pending_cancel.bin";
            offer.total_bytes = 512;
            ft.on_bulk_message(peer, MsgType::FileOffer, serialize(offer));

            ft.cancel_transfer(200);
            bool found_cancelled = false;
            for (const auto& item : ft.transfers()) {
                if (item.transfer_id == 200 && item.status == TransferStatus::Cancelled) {
                    found_cancelled = true;
                }
            }
            CHECK(found_cancelled);
            CHECK(!sent_frames.empty());
            FileDecisionMsg dec;
            CHECK(deserialize(sent_frames.back().data(), sent_frames.back().size(), dec));
            CHECK(dec.transfer_id == 200 && dec.accepted == false);
        }
    }

    if (SUCCEEDED(hr)) CoUninitialize();
    std::cout << "test_clipboard_png PASSED\n";
    return 0;
}
