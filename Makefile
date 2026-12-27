C := dist/atmosphere/contents/420000000000ec00
all:
	@$(MAKE) -C sysmodule
	@$(MAKE) -C overlay
	@$(MAKE) -C gallery
	@mkdir -p $(C)/flags dist/switch/.overlays dist/switch/NXRec
	@cp sysmodule/nxrec.nsp $(C)/exefs.nsp
	@cp sysmodule/toolbox.json $(C)/
	@touch $(C)/flags/boot2.flag
	@cp overlay/NXRec-HUD.ovl dist/switch/.overlays/
	@cp gallery/NXRec.nro dist/switch/NXRec/
