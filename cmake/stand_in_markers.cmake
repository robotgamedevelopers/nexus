# The words that the client lock's stand-in authenticator (src/lock_test_authenticator.cpp, CMake option
# NEXUS_TEST_AUTHENTICATOR) leaves in a binary: the one definition. cmake/no_test_authenticator.cmake looks for them in
# the app after every link, and `nexus-server builds place` refuses a build whose program holds one (the header
# stand_in_markers.h, generated from this list at configure time, split in two halves so that the program that checks
# for the words does not itself hold them). A word has no regex character.
set(NEXUS_STAND_IN_MARKERS "TEST BUILD's authenticator" "lock-test-answer")
