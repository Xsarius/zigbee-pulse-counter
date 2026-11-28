# Programmed over SWD (Tag-Connect TC2030, J3) with a J-Link or an nRF DK's debug-out.
# First runner listed is the default for `west flash`.
board_runner_args(jlink "--device=nRF52840_xxAA" "--speed=4000")
board_runner_args(nrfutil "--nrf-family=NRF52")
include(${ZEPHYR_BASE}/boards/common/jlink.board.cmake)
include(${ZEPHYR_BASE}/boards/common/nrfutil.board.cmake)
