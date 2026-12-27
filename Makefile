# SURFGM_R1 ("表" / Surface) Convenience Makefile
.PHONY: all test win64 clean

all:
	@bash ./build.sh

test: all

win64:
	@bash ./build_win.sh

clean:
	rm -rf build build-win64 build_smf_tests phase1_verify.wav phase3_fx_verify.wav phase4_vst3_verify.wav phase5_gui_*.png
