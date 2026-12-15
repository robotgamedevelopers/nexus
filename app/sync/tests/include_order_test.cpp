namespace nexus::app::sync::test {
int verify_include_order_session_cursor_first();
int verify_include_order_sync_first();
int verify_include_order_prompt_outbox_standalone();
}  // namespace nexus::app::sync::test

int main() {
    const int ok = nexus::app::sync::test::verify_include_order_session_cursor_first() +
                   nexus::app::sync::test::verify_include_order_sync_first() +
                   nexus::app::sync::test::verify_include_order_prompt_outbox_standalone();
    return ok == 3 ? 0 : 1;
}
