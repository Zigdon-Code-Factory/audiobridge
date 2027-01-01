# Client library (MIT) for the ViGEmBus virtual controller driver, which is installed separately.
include(FetchContent)
FetchContent_Declare(
    vigemclient
    GIT_REPOSITORY https://github.com/nefarius/ViGEmClient.git
    GIT_TAG        9e842ba1c3a6efbb90d9b7e9346a55b1a3d10494 # v1.21.222.0
)
FetchContent_MakeAvailable(vigemclient)
target_link_libraries(ViGEmClient PUBLIC setupapi)
