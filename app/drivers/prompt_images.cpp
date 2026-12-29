// The pictures a prompt or a steer names, read and fitted before it is sent (image_fit.h). Reading them takes a file or a
// program, so the engine does it off its loop; the prompt waits at the front of the queue, a steer in its place, and
// nothing behind it overtakes it. models/PromptImages.tla.
#include "sessions.h"

#include <utility>

namespace nexus::app::drivers {

void DriverSessionManager::set_image_fitter(ImageFitter fitter) {
    image_fitter_ = std::move(fitter);
    for (auto& [_, rt] : sessions_) {
        if (rt.adapter) rt.adapter->set_images_first(static_cast<bool>(image_fitter_));
    }
}

std::string DriverSessionManager::images_awaited(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it == sessions_.end() || it->second.images_job == 0 ? std::string() : it->second.images_prompt;
}

bool DriverSessionManager::images_ready(Runtime& rt, const std::string& text) {
    if (!image_fitter_ || !rt.adapter || rt.snap.config.harness == Harness::Mock || !names_incoming(text)) return true;
    if (rt.images_prompt != text || (rt.images_job == 0 && !rt.images)) {
        // One prompt at a time: an answer for another, dropped or stopped meanwhile, goes nowhere (images_read).
        const std::uint64_t job = ++image_jobs_;
        rt.images_prompt = text;
        rt.images.reset();
        rt.images_job = job;
        const bool started = image_fitter_(
            PromptImagesJob{text, rt.adapter->image_cwd()},
            [this, alive = std::weak_ptr<int>(alive_), session = rt.snap.config.session_id, job](PromptImages images) {
                if (!alive.expired()) images_read(session, job, std::move(images));
            });
        if (!started) {
            PromptImages none;
            none.refused.push_back("the files pasted with this prompt could not be read now");
            rt.images = std::make_shared<const PromptImages>(std::move(none));
            rt.images_job = 0;
        }
    }
    if (rt.images_job != 0) return false;
    rt.adapter->set_prompt_images(text, rt.images);
    return true;
}

bool DriverSessionManager::steer_images_ready(Runtime& rt, const std::string& text) {
    return rt.snap.config.harness == Harness::Grok || images_ready(rt, text);
}

std::size_t DriverSessionManager::pictures_to_come(const Runtime& rt, std::string_view text) const {
    if (!image_fitter_ || rt.snap.config.harness == Harness::Mock || !names_incoming(text)) return 0;
    if (rt.images && text.find(rt.images_prompt) != std::string_view::npos) return 0;   // they are in the line
    return kPromptImageBytes / 3 * 4;
}

void DriverSessionManager::images_read(const std::string& session_id, std::uint64_t job, PromptImages images) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end() || it->second.images_job != job) return;
    Runtime& rt = it->second;
    rt.images = std::make_shared<const PromptImages>(std::move(images));
    rt.images_job = 0;
    const bool in_turn = rt.snap.open_turn != 0;
    Status sent = in_turn ? push_pending_steers(rt, last_now_ms_) : drain_queue_internal(rt, last_now_ms_);
    // The person asked for what is queued meanwhile: now it can go, behind the messages that were there (take_queue.cpp), and
    // behind a goal that was there before it.
    const bool takes = rt.take.reads_pictures;
    if (takes && in_turn && sent.is_ok() && !store_.failed()) sent = goals_into_turn(rt, true, last_now_ms_);
    if (takes && in_turn && sent.is_ok() && !store_.failed()) sent = take_queue(session_id, std::string(rt.take.join), last_now_ms_);
    if (rt.images_job == 0) rt.take.reads_pictures = false;
    // And a goal that waited behind either (goal_command.cpp).
    if (in_turn && sent.is_ok() && !store_.failed()) sent = goals_into_turn(rt, takes, last_now_ms_);
    if (!sent.is_ok()) log_line("nexus drivers[" + session_id + "]: a prompt with pictures was not sent: " + sent.message());
}

void DriverSessionManager::images_given(Runtime& rt, std::string_view text, std::uint64_t turn) {
    // Sent: the pictures are let go, and the person is told of each the AI was not given.
    for (const auto& why : rt.adapter->images_refused(text)) {
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{
            SessionSnapshot::TranscriptItem::Kind::Notice, turn,
            scrub_text("A pasted image was not given to " + std::string(harness_name(rt.snap.config.harness)) +
                       " as an image: " + why + ".")});
    }
    if (rt.images && text.find(rt.images_prompt) != std::string_view::npos) forget_images(rt);
}

void DriverSessionManager::forget_images(Runtime& rt) {
    // Let go once sent, or with the prompt a stop dropped; an answer still to come then goes nowhere.
    rt.images.reset();
    rt.images_prompt.clear();
    rt.images_job = 0;
    if (rt.adapter) rt.adapter->set_prompt_images({}, nullptr);
}

} // namespace nexus::app::drivers
