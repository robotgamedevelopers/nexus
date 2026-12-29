#include "app/engine/composer_checkpoint.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

using nexus::app::engine::ComposerCheckpoint;
namespace platform = nexus::core::platform;
namespace window = nexus::app::window;

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::cerr << "line " << __LINE__ << ": " << #expression << '\n'; \
        return 1; \
    } \
} while (false)

// A file from before a draft could hold text, with its commands and without, and the same one written again.
static int check_legacy_drafts(const std::string& path) {
    namespace store = nexus::app::store;
    for (const bool with_commands : {false, true}) {
        store::Writer legacy;
        legacy.u32(with_commands ? 0x3250434Eu : 0x3150434Eu);  // NCP2 or NCP1
        legacy.u32(1);
        legacy.u64(31);
        legacy.str("unfinished");
        legacy.u64(7);
        legacy.u64(2);
        legacy.u32(1);
        legacy.str("old quote");
        legacy.u32(0);
        const store::Bytes commands = with_commands ? store::Bytes{5, 6, 7} : store::Bytes{};
        if (with_commands) legacy.bytes(commands);
        legacy.u32(store::crc32c(store::ByteSpan(legacy.out())));
        CHECK(platform::durable_replace(path, legacy.out().data(), legacy.out().size()).ok());

        ComposerCheckpoint checkpoint(path);
        ComposerCheckpoint::Snapshot snapshot;
        CHECK(checkpoint.load(snapshot).ok());
        const auto& draft = snapshot.drafts.at(31);
        CHECK(draft.text == "unfinished" && draft.held_text.empty());
        CHECK(draft.caret == 7 && draft.selection_anchor == 2);
        CHECK(draft.quoted_text_blocks == std::vector<std::string>{"old quote"});
        CHECK(snapshot.command_recovery == commands);

        // With nothing held it is written as it was read, for the build before this one: also after a message came back
        // and was sent again.
        window::composer::hold_again(snapshot.drafts[31], 8, "refused", {window::QuotedImageRef{}});
        CHECK(!window::composer::take_images(snapshot.drafts[31]).empty());
        snapshot.drafts[31].held_text.clear();
        for (auto& message : snapshot.drafts[31].returned) message.bytes = 0;
        window::composer::forget_sent(snapshot.drafts[31]);
        const std::string before(reinterpret_cast<const char*>(legacy.out().data()), legacy.out().size());
        checkpoint.save(snapshot);
        CHECK(checkpoint.flush().ok());
        std::string after;
        CHECK(platform::read_file(path, ComposerCheckpoint::kMaxBytes, after).ok());
        CHECK(after == before);

        snapshot.drafts[31].held_text = "one\n\ntwo";
        snapshot.drafts[31].returned = {{8, 3, 0}};
        snapshot.drafts[32].held_text = "held only";
        checkpoint.save(std::move(snapshot));
        CHECK(checkpoint.flush().ok());
        ComposerCheckpoint::Snapshot updated;
        CHECK(checkpoint.load(updated).ok());
        CHECK(updated.drafts.at(31).held_text == "one\n\ntwo" && updated.drafts.at(31).returned.size() == 1 &&
              updated.drafts.at(31).returned[0].order == 8 && updated.drafts.at(31).returned[0].bytes == 3);
        CHECK(updated.drafts.at(31).text == "unfinished");
        CHECK(updated.drafts.at(32).held_text == "held only" && updated.drafts.at(32).text.empty());
        CHECK(updated.command_recovery == commands);
    }
    return 0;
}

static int check_command_recovery(const std::string& path) {
    namespace store = nexus::app::store;
    namespace sync = nexus::app::sync;
    store::MemFs fs;
    std::unique_ptr<store::Store> journal;
    CHECK(store::Store::open(fs, "command-recovery", {}, journal).is_ok());
    int executions = 0;
    const auto accept = [&](const sync::SyncCommand& command, store::Transaction& tx,
                            sync::CommandResult& response) {
        ++executions;
        response.accepted = true;
        return tx.put("turns", "1", command.payload);
    };
    sync::WindowOptions options;
    options.durable_commands = true;
    const store::Bytes prompt{'h', 'e', 'l', 'l', 'o'};
    std::uint64_t sequence = 0;

    {
        sync::MemoryChannelPair link;
        sync::ServerSync server(*journal, link.server_side());
        server.set_command_handler(accept);
        CHECK(server.start().is_ok());
        sync::WindowSync window(link.window_side(), options);
        CHECK(window.tick().is_ok());
        CHECK(window.send_command("submit", prompt, &sequence).is_ok());
        CHECK(window.tick().is_ok() && server.tick().is_ok());
        CHECK(executions == 0);

        ComposerCheckpoint checkpoint(path);
        ComposerCheckpoint::Snapshot snapshot;
        snapshot.drafts[11].text = "hello";
        snapshot.drafts[27].text = "keep me";
        snapshot.commands = window.command_checkpoint_range();
        CHECK(window.save_handover(snapshot.command_recovery, false).is_ok());
        platform::Lock locked;
        CHECK(platform::Lock::try_acquire(path + ".lock", locked).ok());
        checkpoint.save(snapshot);
        CHECK(checkpoint.flush().code == platform::Code::busy);
        window.allow_checkpointed_commands(checkpoint.persisted_commands());
        CHECK(window.tick().is_ok() && server.tick().is_ok());
        CHECK(executions == 0);

        locked.release();
        checkpoint.save(std::move(snapshot));
        CHECK(checkpoint.flush().ok());
        window.allow_checkpointed_commands(checkpoint.persisted_commands());
        CHECK(window.tick().is_ok() && server.tick().is_ok());
        CHECK(executions == 1);

        // The first window has received the ACK, but the checkpoint has yet to
        // record the composer clear. A tick and a reconnect still must not tell
        // the server to discard the response.
        CHECK(window.tick().is_ok());
        const auto response = window.take_command_result(sequence);
        CHECK(response && response->accepted);
        window.on_link_reconnected();
        CHECK(window.tick().is_ok() && server.tick().is_ok());
        CHECK(executions == 1);
    }

    {
        sync::MemoryChannelPair link;
        sync::ServerSync server(*journal, link.server_side());
        server.set_command_handler(accept);
        CHECK(server.start().is_ok());
        sync::WindowSync window(link.window_side(), options);
        ComposerCheckpoint checkpoint(path);
        ComposerCheckpoint::Snapshot recovered;
        CHECK(checkpoint.load(recovered).ok());
        CHECK(recovered.drafts.at(11).text == "hello");
        CHECK(window.restore_handover(recovered.command_recovery, true).is_ok());
        CHECK(window.pending_command_count() == 1);
        window.allow_checkpointed_commands(window.command_checkpoint_range());
        CHECK(window.tick().is_ok() && server.tick().is_ok() && window.tick().is_ok());
        CHECK(executions == 1 && server.deduped_cmds() == 1);
        const auto response = window.take_command_result(sequence);
        CHECK(response && response->accepted);
        CHECK(journal->get("turns", "1")->value == prompt);

        recovered.drafts.erase(11);
        recovered.commands = window.command_checkpoint_range();
        CHECK(window.save_handover(recovered.command_recovery, false).is_ok());
        checkpoint.save(std::move(recovered));
        CHECK(checkpoint.flush().ok());
        window.allow_checkpointed_commands(checkpoint.persisted_commands());
        CHECK(window.tick().is_ok() && server.tick().is_ok());
    }

    ComposerCheckpoint cold_open(path);
    ComposerCheckpoint::Snapshot recovered;
    CHECK(cold_open.load(recovered).ok());
    CHECK(recovered.drafts.count(11) == 0);
    CHECK(recovered.drafts.at(27).text == "keep me");
    sync::MemoryChannelPair link;
    sync::WindowSync clean(link.window_side(), options);
    CHECK(clean.restore_handover(recovered.command_recovery, true).is_ok());
    CHECK(clean.pending_command_count() == 0);
    CHECK(clean.command_checkpoint_range().acked_through == sequence);
    std::puts("Durable command gating, ACK replay and composer clear passed");
    return 0;
}

// A write that fails after it replaced the file (its directory cannot be opened to be synced) has written it.
int check_replaced_but_unsynced(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    CHECK(fs::create_directory(dir));
    ComposerCheckpoint checkpoint((dir / "unsynced.bin").string());
    ComposerCheckpoint::Snapshot first;
    first.drafts[3].text = "first";
    checkpoint.save(first);
    CHECK(checkpoint.flush().ok());
    fs::permissions(dir, fs::perms::owner_write | fs::perms::owner_exec);
    first.drafts[3].text = "second";
    first.commands = {5, 4};
    checkpoint.save(first);
    const auto status = checkpoint.flush();
    fs::permissions(dir, fs::perms::owner_all);
    CHECK(status.ok() && checkpoint.persisted_commands().last_sequence == 5 && !checkpoint.failing());
    ComposerCheckpoint::Snapshot read;
    CHECK(ComposerCheckpoint((dir / "unsynced.bin").string()).load(read).ok() && read.drafts.at(3).text == "second");
    return 0;
}


static int check_unready_left_out(const std::string& path) {
    window::DraftState draft;
    draft.text = "keep";
    draft.returned = {{7, 0, 2}};
    window::QuotedImageRef ready;
    ready.path = "ready.txt";
    ready.original_bytes = {9};
    window::QuotedImageRef loading;
    loading.path = "loading.txt";
    loading.file_state = window::QuotedFileState::Loading;
    loading.file_load = 4;
    window::QuotedImageRef failed;
    failed.path = "notes";
    failed.file_state = window::QuotedFileState::Failed;
    failed.file_error = "Paste individual files up to 32 MiB each.";
    draft.quoted_images = {ready, loading, failed};
    const auto saved = window::draft_as_saved(draft);
    CHECK(saved.draft.text == "keep");
    CHECK(saved.draft.quoted_images.size() == 1);
    CHECK(saved.draft.quoted_images[0].path == "ready.txt");
    CHECK(saved.draft.quoted_images[0].original_bytes == (std::vector<std::uint8_t>{9}));
    CHECK(saved.draft.returned.size() == 1 && saved.draft.returned[0].images == 1);
    CHECK(saved.left_out.size() == 2);
    CHECK(saved.left_out[0] == "loading.txt was still loading, so it was not saved with the draft.");
    CHECK(saved.left_out[1] == "notes was not saved with the draft. Paste individual files up to 32 MiB each.");

    ComposerCheckpoint checkpoint(path);
    ComposerCheckpoint::Drafts drafts;
    drafts.emplace(11, draft);
    window::DraftState only_failed;
    only_failed.quoted_images.push_back(failed);
    drafts.emplace(12, std::move(only_failed));
    checkpoint.save({std::move(drafts), {}, {}});
    CHECK(checkpoint.flush().ok());
    ComposerCheckpoint::Snapshot loaded;
    CHECK(checkpoint.load(loaded).ok());
    CHECK(loaded.drafts.count(12) == 0);
    const auto& back = loaded.drafts.at(11);
    CHECK(back.text == "keep");
    CHECK(back.quoted_images.size() == 1);
    CHECK(back.quoted_images[0].path == "ready.txt");
    CHECK(back.quoted_images[0].original_bytes == (std::vector<std::uint8_t>{9}));
    CHECK(back.quoted_images[0].file_state == window::QuotedFileState::Ready);
    CHECK(back.returned.size() == 1 && back.returned[0].order == 7 && back.returned[0].images == 1);
    return 0;
}


// A file's bytes are left out of the checkpoint, with no left-out line, and a picture is still written.
static int check_file_bytes_stay_out(const std::string& path) {
    window::DraftState draft;
    draft.text = "keep";
    window::QuotedImageRef picture;
    picture.path = "pic.png";
    picture.original_bytes = {9};
    window::QuotedImageRef file;
    file.path = "notes.txt";
    file.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(std::vector<std::uint8_t>{1, 2, 3});
    draft.quoted_images = {picture, file};
    const auto saved = window::draft_as_saved(draft);
    CHECK(saved.draft.text == "keep");
    CHECK(saved.left_out.empty());
    CHECK(saved.draft.quoted_images.size() == 1);
    CHECK(saved.draft.quoted_images[0].path == "pic.png");
    CHECK(saved.draft.quoted_images[0].original_bytes == (std::vector<std::uint8_t>{9}));
    ComposerCheckpoint checkpoint(path);
    ComposerCheckpoint::Drafts drafts;
    drafts.emplace(11, draft);
    checkpoint.save({std::move(drafts), {}, {}});
    CHECK(checkpoint.flush().ok());
    ComposerCheckpoint::Snapshot loaded;
    CHECK(checkpoint.load(loaded).ok());
    const auto& back = loaded.drafts.at(11);
    CHECK(back.text == "keep");
    CHECK(back.quoted_images.size() == 1);
    CHECK(back.quoted_images[0].original_bytes == (std::vector<std::uint8_t>{9}));
    CHECK(!back.quoted_images[0].file_bytes);
    return 0;
}

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const auto dir = std::filesystem::path(argv[1]) /
        ("composer-checkpoint-test-" + std::to_string(platform::current_process_id()));
    CHECK(std::filesystem::create_directory(dir));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{dir};
    const auto path = (dir / "composers.bin").string();
    CHECK(check_legacy_drafts((dir / "legacy.bin").string()) == 0);
    CHECK(check_command_recovery((dir / "pending.bin").string()) == 0);
    CHECK(check_replaced_but_unsynced(dir / "unsynced") == 0);
    CHECK(check_unready_left_out((dir / "unready.bin").string()) == 0);
    CHECK(check_file_bytes_stay_out((dir / "file-bytes.bin").string()) == 0);

    const pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        ComposerCheckpoint checkpoint(path);
        ComposerCheckpoint::Drafts drafts;
        drafts[11].text = "first session\nnotes";
        drafts[11].caret = 5;
        drafts[11].selection_anchor = 2;
        checkpoint.save({drafts, {}, {}});
        drafts[27].text = "second session";
        drafts[27].quoted_text_blocks.push_back("quote");
        drafts[27].quoted_images.push_back(window::QuotedImageRef{
            "relative.png", "blob", "alt", {1, 2, 3}, {window::ImageFormat::Png, 1, 1}});
        checkpoint.save({drafts, {}, {}});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            ComposerCheckpoint::Snapshot written;
            if (checkpoint.load(written).ok() && written.drafts.size() == 2) std::_Exit(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::_Exit(1);
    }
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    {
        ComposerCheckpoint restarted(path);
        ComposerCheckpoint::Snapshot snapshot;
        CHECK(restarted.load(snapshot).ok());
        auto& drafts = snapshot.drafts;
        CHECK(drafts.size() == 2);
        CHECK(drafts.at(11).text == "first session\nnotes");
        CHECK(drafts.at(11).caret == 5 && drafts.at(11).selection_anchor == 2);
        CHECK(drafts.at(27).text == "second session");
        CHECK(drafts.at(27).quoted_text_blocks == std::vector<std::string>{"quote"});
        CHECK(drafts.at(27).quoted_images.size() == 1);
        CHECK(drafts.at(27).quoted_images.front().original_bytes == (std::vector<std::uint8_t>{1, 2, 3}));
        drafts.erase(11);
        restarted.save(std::move(snapshot));
    }
    ComposerCheckpoint reopened(path);
    ComposerCheckpoint::Snapshot restored;
    CHECK(reopened.load(restored).ok() && restored.drafts.size() == 1 && restored.drafts.count(27) == 1);
    const std::string truncated = "NCP1";
    CHECK(platform::durable_replace(path, truncated.data(), truncated.size()).ok());
    CHECK(reopened.load(restored).code == platform::Code::invalid && restored.drafts.count(27) == 1);
}
