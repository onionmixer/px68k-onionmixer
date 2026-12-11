#ifdef  __cplusplus
extern "C" {
#endif 

#include <SDL.h>
#ifdef USE_OGLES11
#include <SDL_opengles.h>
#endif
#include <getopt.h>
#include "common.h"
#include "fileio.h"
#include "timer.h"
#include "keyboard.h"
#include "prop.h"
#include "status.h"
#include "joystick.h"
#include "mkcgrom.h"
#include "winx68k.h"
#include "windraw.h"
#include "winui.h"
#include "../x68k/m68000.h" // xxx
#include "../m68000/m68000.h"
#include "../x68k/memory.h"
#include "mfp.h"
#include "opm.h"
#include "bg.h"
#include "adpcm.h"
#include "mercury.h"
#include "crtc.h"
#include "mfp.h"
#include "fdc.h"
#include "fdd.h"
#include "dmac.h"
#include "irqh.h"
#include "ioc.h"
#include "rtc.h"
#include "sasi.h"
#include "scsi.h"
#include "sysport.h"
#include "bg.h"
#include "palette.h"
#include "crtc.h"
#include "pia.h"
#include "scc.h"
#include "serial.h"
#include "midi.h"
#include "sram.h"
#include "gvram.h"
#include "tvram.h"
#include "mouse.h"

#include "dswin.h"
#include "fmg_wrap.h"

#ifdef RFMDRV
int rfd_sock;
#endif

  //#define WIN68DEBUG

#ifdef WIN68DEBUG
#include "d68k.h"
#endif

//#include "../icons/keropi_mono.xbm"

#define	APPNAME	"Keropi"

extern	WORD	BG_CHREND;
extern	WORD	BG_BGTOP;
extern	WORD	BG_BGEND;
extern	BYTE	BG_CHRSIZE;

#if defined(ANDROID) || TARGET_OS_IPHONE
extern SDL_TouchID touchId;
#endif

const	BYTE	PrgName[] = "Keropi";
const	BYTE	PrgTitle[] = APPNAME;

char	winx68k_dir[MAX_PATH];
char	winx68k_ini[MAX_PATH];

WORD	VLINE_TOTAL = 567;
DWORD	VLINE = 0;
DWORD	vline = 0;

extern	int	SplashFlag;

BYTE DispFrame = 0;
DWORD SoundSampleRate;

unsigned int hTimerID = 0;
DWORD TimerICount = 0;
extern DWORD timertick;
BYTE traceflag = 0;

BYTE ForceDebugMode = 0;
DWORD skippedframes = 0;

static int ClkUsed = 0;
static int FrameSkipCount = 0;
static int FrameSkipQueue = 0;

#ifdef __cplusplus
};
#endif

SDL_Window *sdl_window;
int realdisp_w, realdisp_h;

void
WinX68k_SCSICheck(void)
{
	// SCSI detection is disabled due to false positive issues
	// The pattern 0xFC00 0x0000 can occur in non-SCSI ROMs like iplromxv.dat
	// TODO: Implement more robust SCSI detection if needed

	// Copy IPL ROM to address 0 (SASI mode)
	memcpy(IPL, &IPL[0x20000], 0x20000);
}

int
WinX68k_LoadROMs(void)
{
	static const char *BIOSFILE[] = {
		"iplrom.dat", "iplrom30.dat", "iplromco.dat", "iplromxv.dat"
	};
	static const char FONTFILE[] = "cgrom.dat";
	static const char FONTFILETMP[] = "cgrom.tmp";
	FILEH fp;
	int i;
	BYTE tmp;

	// ===== IPL ROM loading =====
	fp = 0;

	// 1) If custom path specified via --iplrom, try File_Open() first
	//    (supports both absolute and relative paths from CWD)
	if (Config.IplromPath[0] != '\0') {
		fp = File_Open(Config.IplromPath);
		if (fp == 0) {
			printf("Cannot open IPL ROM file: %s\n", Config.IplromPath);
		}
	}

	// 2) If no custom path or failed, search in default directory (~/.keropi/)
	if (fp == 0) {
		for (i = 0; fp == 0 && i < NELEMENTS(BIOSFILE); ++i) {
			fp = File_OpenCurDir((char *)BIOSFILE[i]);
		}
	}

	if (fp == 0) {
		Error("BIOS ROM image not found.");
		return FALSE;
	}

	File_Read(fp, &IPL[0x20000], 0x20000);
	File_Close(fp);

	WinX68k_SCSICheck();	// SCSI IPL check

	// Byte swap
	for (i = 0; i < 0x40000; i += 2) {
		tmp = IPL[i];
		IPL[i] = IPL[i + 1];
		IPL[i + 1] = tmp;
	}

	// ===== Font ROM (CGROM) loading =====
	fp = 0;

	// 1) If custom path specified via --cgrom, try File_Open() first
	if (Config.CgromPath[0] != '\0') {
		fp = File_Open(Config.CgromPath);
		if (fp == 0) {
			printf("Cannot open CGROM file: %s\n", Config.CgromPath);
		}
	}

	// 2) If no custom path or failed, search in default directory
	if (fp == 0) {
		fp = File_OpenCurDir((char *)FONTFILE);
		if (fp == 0) {
			fp = File_OpenCurDir((char *)FONTFILETMP);
		}
	}

	if (fp == 0) {
		printf("Font ROM image not found.\n");
		return FALSE;
	}

	File_Read(fp, FONT, 0xc0000);
	File_Close(fp);

	return TRUE;
}

int
WinX68k_Reset(void)
{
	DWORD initial_sp, initial_pc;

	OPM_Reset();

	C68k_Reset(&C68K);

	// Read initial SP and PC from reset vectors
	// X68000 hardware: The last half of IPLROM (offset 0x10000) is mapped to $000000 on reset
	// After WinX68k_LoadROMs: ROM is copied to IPL[0..0x1FFFF] and byte-swapped
	// So reset vectors are at IPL[0x10000] (ROM offset 0x10000)
	// M68000 is big-endian, but IPL is byte-swapped for little-endian host access
	initial_sp = (IPL[0x10001]<<24)|(IPL[0x10000]<<16)|(IPL[0x10003]<<8)|IPL[0x10002];
	initial_pc = (IPL[0x10005]<<24)|(IPL[0x10004]<<16)|(IPL[0x10007]<<8)|IPL[0x10006];

	// Copy reset vectors to RAM address 0 (as MAME does)
	// The last half of IPLROM is mapped to $000000 on reset
	memcpy(MEM, &IPL[0x10000], 8);

	C68k_Set_Reg(&C68K, C68K_A7, initial_sp);
	C68k_Set_Reg(&C68K, C68K_PC, initial_pc);

	Memory_Init();
	CRTC_Init();
	DMA_Init();
	MFP_Init();
	FDC_Init();
	FDD_Reset();
	SASI_Init();
	SCSI_Init();
	IOC_Init();
	SCC_Init();
	PIA_Init();
	RTC_Init();
	TVRAM_Init();
	GVRAM_Init();
	BG_Init();
	Pal_Init();
	IRQH_Init();
	MIDI_Init();
	//WinDrv_Init();

	C68K.ICount = 0;
	m68000_ICountBk = 0;
	ICount = 0;

	DSound_Stop();
	SRAM_VirusCheck();
	//CDROM_Init();
	DSound_Play();

	return TRUE;
}


int
WinX68k_Init(void)
{
#ifdef PSP
#define MEM_SIZE 0x400000
#else
#define MEM_SIZE 0xc00000
#endif
	IPL = (BYTE*)malloc(0x40000);
	MEM = (BYTE*)malloc(MEM_SIZE);
	FONT = (BYTE*)malloc(0xc0000);

	if (MEM)
		ZeroMemory(MEM, MEM_SIZE);

	if (MEM && FONT && IPL) {
	  	m68000_init();  
		return TRUE;
	} else
		return FALSE;
}

void
WinX68k_Cleanup(void)
{

	if (IPL) {
		free(IPL);
		IPL = 0;
	}
	if (MEM) {
		free(MEM);
		MEM = 0;
	}
	if (FONT) {
		free(FONT);
		FONT = 0;
	}
}

#define CLOCK_SLICE 200
// -----------------------------------------------------------------------------------
// 
// -----------------------------------------------------------------------------------
void WinX68k_Exec(void)
{
	//char *test = NULL;
	int clk_total, clkdiv, usedclk, hsync, clk_next, clk_count, clk_line=0;
	int KeyIntCnt = 0, MouseIntCnt = 0;
	DWORD t_start = timeGetTime(), t_end;

	if ( Config.FrameRate != 7 ) {
		DispFrame = (DispFrame+1)%Config.FrameRate;
	} else {				// Auto Frame Skip
		if ( FrameSkipQueue ) {
			if ( FrameSkipCount>15 ) {
				FrameSkipCount = 0;
				FrameSkipQueue++;
				DispFrame = 0;
			} else {
				FrameSkipCount++;
				FrameSkipQueue--;
				DispFrame = 1;
			}
		} else {
			FrameSkipCount = 0;
			DispFrame = 0;
		}
	}

	vline = 0;
	clk_count = -ICount;
	clk_total = CRTC_GetVSyncClock();
	if (Config.XVIMode == 1) {
		clk_total = (clk_total*16)/10;
		clkdiv = 16;
	} else if (Config.XVIMode == 2) {
		clk_total = (clk_total*24)/10;
		clkdiv = 24;
	} else {
		clkdiv = 10;
	}
	ICount += clk_total;
	clk_next = (clk_total/VLINE_TOTAL);
	hsync = 1;

	do {
		int m, n = (ICount>CLOCK_SLICE)?CLOCK_SLICE:ICount;
		C68K.ICount = m68000_ICountBk = 0;			// CARAT

		if ( hsync ) {
			hsync = 0;
			clk_line = 0;
			MFP_Int(0);
			if ( (vline>=CRTC_VSTART)&&(vline<CRTC_VEND) )
				VLINE = ((vline-CRTC_VSTART)*CRTC_VStep)/2;
			else
				VLINE = (DWORD)-1;
			if ( (!(MFP[MFP_AER]&0x40))&&(vline==CRTC_IntLine) )
				MFP_Int(1);
			if ( MFP[MFP_AER]&0x10 ) {
				if ( vline==CRTC_VSTART )
					MFP_Int(9);
			} else {
				if ( CRTC_VEND>=VLINE_TOTAL ) {
					if ( (long)vline==(CRTC_VEND-VLINE_TOTAL) ) MFP_Int(9);		// TOTAL<VEND
				} else {
					if ( (long)vline==(VLINE_TOTAL-1) ) MFP_Int(9);
				}
			}
		}

#ifdef WIN68DEBUG
		if (traceflag/*&&fdctrace*/)
		{
			FILE *fp;
			static DWORD oldpc;
			int i;
			char buf[200];
			fp=fopen("_trace68.txt", "a");
			for (i=0; i<HSYNC_CLK; i++)
			{
				m68k_disassemble(buf, C68k_Get_Reg(&C68K, C68K_PC));
//				if (MEM[0xa84c0]) /**test=1; */tracing=1000;
//				if (regs.pc==0x9d2a) tracing=5000;
//				if ((regs.pc>=0x2000)&&((regs.pc<=0x8e0e0))) tracing=50000;
//				if (regs.pc<0x10000) tracing=1;
//				if ( (regs.pc&1) )
//				fp=fopen("_trace68.txt", "a");
//				if ( (regs.pc==0x7176) /*&& (Memory_ReadW(oldpc)==0xff1a)*/ ) tracing=100;
//				if ( (/*((regs.pc>=0x27000) && (regs.pc<=0x29000))||*/((regs.pc>=0x27000) && (regs.pc<=0x29000))) && (oldpc!=regs.pc))
				if (/*fdctrace&&*/(oldpc != C68k_Get_Reg(&C68K, C68K_PC)))
				{
//					//tracing--;
				  fprintf(fp, "D0:%08X D1:%08X D2:%08X D3:%08X D4:%08X D5:%08X D6:%08X D7:%08X CR:%04X\n", C68K.D[0], C68K.D[1], C68K.D[2], C68K.D[3], C68K.D[4], C68K.D[5], C68K.D[6], C68K.D[7], 0/* xxx 0 C68K.ccr */);
				  fprintf(fp, "A0:%08X A1:%08X A2:%08X A3:%08X A4:%08X A5:%08X A6:%08X A7:%08X SR:%04X\n", C68K.A[0], C68K.A[1], C68K.A[2], C68K.A[3], C68K.A[4], C68K.A[5], C68K.A[6], C68K.A[7], C68k_Get_Reg(&C68K, C68K_SR) >> 8/* regs.sr_high*/);
					fprintf(fp, "<%04X> (%08X ->) %08X : %s\n", Memory_ReadW(C68k_Get_Reg(&C68K, C68K_PC)), oldpc, C68k_Get_Reg(&C68K, C68K_PC), buf);
				}
				oldpc = C68k_Get_Reg(&C68K, C68K_PC);
				C68K.ICount = 1;
				C68k_Exec(&C68K, C68K.ICount);
			}
			fclose(fp);
			usedclk = clk_line = HSYNC_CLK;
			clk_count = clk_next;
		}
		else
#endif
		{
			C68K.ICount = n;
			C68k_Exec(&C68K, C68K.ICount);
			m = (n-C68K.ICount-m68000_ICountBk);
			ClkUsed += m*10;
			usedclk = ClkUsed/clkdiv;
			clk_line += usedclk;
			ClkUsed -= usedclk*clkdiv;
			ICount -= m;
			clk_count += m;
			C68K.ICount = m68000_ICountBk = 0;
		}

		MFP_Timer(usedclk);
		RTC_Timer(usedclk);
		DMA_Exec(0);
		DMA_Exec(1);
		DMA_Exec(2);

		if ( clk_count>=clk_next ) {
			//OPM_RomeoOut(Config.BufferSize*5);
			//MIDI_DelayOut((Config.MIDIAutoDelay)?(Config.BufferSize*5):Config.MIDIDelay);
			MFP_TimerA();
			if ( (MFP[MFP_AER]&0x40)&&(vline==CRTC_IntLine) )
				MFP_Int(1);
			if ( (!DispFrame)&&(vline>=CRTC_VSTART)&&(vline<CRTC_VEND) ) {
				if ( CRTC_VStep==1 ) {				// HighReso 256dot2
					if ( vline%2 )
						WinDraw_DrawLine();
				} else if ( CRTC_VStep==4 ) {		// LowReso 512dot
					WinDraw_DrawLine();				// 12
					VLINE++;
					WinDraw_DrawLine();
				} else {							// High 512dot / Low 256dot
					WinDraw_DrawLine();
				}
			}

			ADPCM_PreUpdate(clk_line);
			OPM_Timer(clk_line);
			MIDI_Timer(clk_line);
#ifndef	NO_MERCURY
			Mcry_PreUpdate(clk_line);
#endif

			KeyIntCnt++;
			if ( KeyIntCnt>(VLINE_TOTAL/4) ) {
				KeyIntCnt = 0;
				Keyboard_Int();
			}
			MouseIntCnt++;
			if ( MouseIntCnt>(VLINE_TOTAL/8) ) {
				MouseIntCnt = 0;
				SCC_IntCheck();
			}
			DSound_Send0(clk_line);

			vline++;
			clk_next  = (clk_total*(vline+1))/VLINE_TOTAL;
			hsync = 1;
		}
	} while ( vline<VLINE_TOTAL );

	if ( CRTC_Mode&2 ) {		// FastClrPITAPAT
		if ( CRTC_FastClr ) {	// FastClr=1  CRTC_Mode&2
			CRTC_FastClr--;
			if ( !CRTC_FastClr )
				CRTC_Mode &= 0xfd;
		} else {				// FastClr
			if ( CRTC_Regs[0x29]&0x10 )
				CRTC_FastClr = 1;
			else
				CRTC_FastClr = 2;
			TVRAM_SetAllDirty();
			GVRAM_FastClear();
		}
	}

#ifdef PSP
	Joystick_Update(FALSE);
#else
	Joystick_Update(FALSE, SDLK_UNKNOWN);
#endif
	FDD_SetFDInt();
	if ( !DispFrame )
		WinDraw_Draw();
	TimerICount += clk_total;

	t_end = timeGetTime();
	if ( (int)(t_end-t_start)>((CRTC_Regs[0x29]&0x10)?14:16) ) {
		FrameSkipQueue += ((t_end-t_start)/((CRTC_Regs[0x29]&0x10)?14:16))+1;
		if ( FrameSkipQueue>100 )
			FrameSkipQueue = 100;
	}
}

//
// Command line option definitions
//
static struct option long_options[] = {
	{"help",       no_argument,       0, 'h'},
	{"iplrom",     required_argument, 0, 'I'},
	{"cgrom",      required_argument, 0, 'C'},
	{"fdd0",       required_argument, 0, '0'},
	{"fdd1",       required_argument, 0, '1'},
	{"hdd0",       required_argument, 0, 'A'},
	{"hdd1",       required_argument, 0, 'B'},
	{"scsirom",    required_argument, 0, 'S'},
	{"scsiintrom", required_argument, 0, 's'},
	{"serial",     required_argument, 0, 'R'},
	{0, 0, 0, 0}
};

// Host serial device given by --serial (not saved to config)
static const char *serial_cli_arg = NULL;

static void print_help(const char *progname)
{
	printf("PX68K - Sharp X68000 Emulator Ver.%s\n", PX68KVERSTR);
	printf("\n");
	printf("Usage: %s [options] [fdd0_image] [fdd1_image]\n", progname);
	printf("\n");
	printf("Options:\n");
	printf("  -h, --help          Show this help message\n");
	printf("  --iplrom <file>     Set IPL ROM file path\n");
	printf("  --cgrom <file>      Set CGROM (font) file path\n");
	printf("  --fdd0 <file>       Set FDD0 disk image\n");
	printf("  --fdd1 <file>       Set FDD1 disk image\n");
	printf("  --hdd0 <file>       Set HDD0 (SASI #0) disk image\n");
	printf("  --hdd1 <file>       Set HDD1 (SASI #1) disk image\n");
	printf("  --scsirom <file>    Set External SCSI ROM (CZ-6BS1)\n");
	printf("  --scsiintrom <file> Set Internal SCSI ROM\n");
	printf("  --serial <device>   Connect RS-232C to host serial device (not saved)\n");
	printf("\n");
	printf("Path handling:\n");
	printf("  All file options support both absolute and relative paths.\n");
	printf("  Relative paths are resolved from the current working directory.\n");
	printf("\n");
	printf("ROM files:\n");
	printf("  IPL ROM: iplrom.dat, iplrom30.dat, iplromco.dat, iplromxv.dat\n");
	printf("  Font ROM: cgrom.dat (or cgrom.tmp)\n");
	printf("  Default location: ~/.keropi/\n");
	printf("\n");
	printf("Note: ROM path options (--iplrom, --cgrom, --scsirom, --scsiintrom)\n");
	printf("  are saved and will be reused in subsequent sessions.\n");
	printf("\n");
	printf("Supported disk formats: XDF, D88, DIM, 2HD, HDF\n");
}

static int parse_command_line(int argc, char *argv[])
{
	int c;
	int option_index = 0;

	// Reset getopt
	optind = 1;

	while ((c = getopt_long(argc, argv, "h", long_options, &option_index)) != -1) {
		switch (c) {
		case 'h':
			print_help(argv[0]);
			return -1;  // Signal to exit
		case 'I':  // --iplrom
			strncpy(Config.IplromPath, optarg, MAX_PATH - 1);
			Config.IplromPath[MAX_PATH - 1] = '\0';
			break;
		case 'C':  // --cgrom
			strncpy(Config.CgromPath, optarg, MAX_PATH - 1);
			Config.CgromPath[MAX_PATH - 1] = '\0';
			break;
		case '0':  // --fdd0
			strncpy(Config.FDDImage[0], optarg, MAX_PATH - 1);
			Config.FDDImage[0][MAX_PATH - 1] = '\0';
			break;
		case '1':  // --fdd1
			strncpy(Config.FDDImage[1], optarg, MAX_PATH - 1);
			Config.FDDImage[1][MAX_PATH - 1] = '\0';
			break;
		case 'A':  // --hdd0
			strncpy(Config.HDImage[0], optarg, MAX_PATH - 1);
			Config.HDImage[0][MAX_PATH - 1] = '\0';
			break;
		case 'B':  // --hdd1
			strncpy(Config.HDImage[1], optarg, MAX_PATH - 1);
			Config.HDImage[1][MAX_PATH - 1] = '\0';
			break;
		case 'S':  // --scsirom (external SCSI ROM)
			strncpy(Config.ScsiExtRomPath, optarg, MAX_PATH - 1);
			Config.ScsiExtRomPath[MAX_PATH - 1] = '\0';
			break;
		case 's':  // --scsiintrom (internal SCSI ROM)
			strncpy(Config.ScsiIntRomPath, optarg, MAX_PATH - 1);
			Config.ScsiIntRomPath[MAX_PATH - 1] = '\0';
			break;
		case 'R':  // --serial (host serial device, checked in main)
			serial_cli_arg = optarg;
			break;
		case '?':
			// getopt_long already printed an error message
			return -1;
		default:
			break;
		}
	}

	// Handle positional arguments (legacy support)
	// Only use them if --fdd0/--fdd1 weren't specified
	int pos_arg_index = 0;
	while (optind < argc && pos_arg_index < 2) {
		if (pos_arg_index == 0 && Config.FDDImage[0][0] == '\0') {
			strncpy(Config.FDDImage[0], argv[optind], MAX_PATH - 1);
			Config.FDDImage[0][MAX_PATH - 1] = '\0';
		} else if (pos_arg_index == 1 && Config.FDDImage[1][0] == '\0') {
			strncpy(Config.FDDImage[1], argv[optind], MAX_PATH - 1);
			Config.FDDImage[1][MAX_PATH - 1] = '\0';
		}
		optind++;
		pos_arg_index++;
	}

	return 0;
}

//
// main
//
#ifdef PSP

#include <pspmoduleinfo.h>
#include <psppower.h>
#include <pspctrl.h>
#include <pspkernel.h>
#include <pspgu.h>

int exit_flag = 0;

int exit_callback(int arg1, int arg2, void *common)
{
	exit_flag = 1;

	return 0;
}

int CallbackThread(SceSize args, void *argp)
{
	int cbid;

	cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
	sceKernelRegisterExitCallback(cbid); //SetExitCallback(cbid);

	sceKernelSleepThreadCB(); //KernelPollCallbacks();

	return 0;
}

int SetupCallbacks(void)
{
	int thid;

	thid = sceKernelCreateThread("update_thread", CallbackThread,
				     0x11, 0xFA0, 0, 0);
	if (thid >= 0) {
		sceKernelStartThread(thid, 0, 0);
	}

	return thid;
}

PSP_HEAP_SIZE_KB(-1024);

extern "C" int
SDL_main(int argc, char *argv[])
#else
int main(int argc, char *argv[])
#endif
{
#ifndef PSP
	SDL_Event ev;
	SDL_Keycode menu_key_down;
#endif
#if defined(ANDROID) || TARGET_OS_IPHONE
	int vk_cnt = -1;
	int menu_cnt = -1;
	BYTE state;
#endif
	int sdlaudio = -1;
	enum {menu_out, menu_enter, menu_in};
	int menu_mode = menu_out;

#ifdef PSP
	SetupCallbacks();
	scePowerSetClockFrequency(333, 333, 166);

	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
#endif

	p6logd("PX68K Ver.%s\n", PX68KVERSTR);

#ifdef RFMDRV
	struct sockaddr_in dest;

	memset(&dest, 0, sizeof(dest));
	dest.sin_port = htons(2151);
	dest.sin_family = AF_INET;
	dest.sin_addr.s_addr = inet_addr("127.0.0.1");

	rfd_sock = socket(AF_INET, SOCK_STREAM, 0);
	connect (rfd_sock, (struct sockaddr *)&dest, sizeof(dest));
#endif

	if (set_modulepath(winx68k_dir, sizeof(winx68k_dir)))
		return 1;

	dosio_init();
	file_setcd(winx68k_dir);
	puts(winx68k_dir);

	LoadConfig();

	// Parse command line options (after LoadConfig to allow overrides)
	if (parse_command_line(argc, argv) < 0) {
		return 0;  // --help was shown or error occurred
	}

	if (serial_cli_arg != NULL) {
		size_t len = strlen(serial_cli_arg);
		if (len == 0 || len >= SERIAL_DEVICE_PATH_LEN) {
			fprintf(stderr, "Error: --serial device path must be 1-%d characters\n",
				SERIAL_DEVICE_PATH_LEN - 1);
			return 1;
		}
	}

#ifndef NOSOUND
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) {
		p6logd("SDL_Init error\n");		
#endif
		if (SDL_Init(SDL_INIT_VIDEO) < 0) {
			return 1;
		}
#ifndef NOSOUND
	} else {
		sdlaudio = 0;
	}
#endif

#ifdef USE_OGLES11
	SDL_DisplayMode sdl_dispmode;
	SDL_GetCurrentDisplayMode(0, &sdl_dispmode);
	p6logd("width: %d height: %d", sdl_dispmode.w, sdl_dispmode.h);
	// 
	realdisp_w = sdl_dispmode.w, realdisp_h = sdl_dispmode.h;

	SDL_GL_SetAttribute( SDL_GL_CONTEXT_MAJOR_VERSION, 1 );
	SDL_GL_SetAttribute( SDL_GL_CONTEXT_MINOR_VERSION, 1 );

	SDL_GL_SetAttribute( SDL_GL_DOUBLEBUFFER, 1 ); 

#if TARGET_OS_IPHONE
	sdl_window = SDL_CreateWindow(APPNAME" SDL", 0, 0, FULLSCREEN_WIDTH, FULLSCREEN_HEIGHT, SDL_WINDOW_OPENGL|SDL_WINDOW_SHOWN|SDL_WINDOW_BORDERLESS|SDL_WINDOW_ALLOW_HIGHDPI);
#else
	// for Android: window size
	sdl_window = SDL_CreateWindow(APPNAME" SDL", 0, 0, FULLSCREEN_WIDTH, FULLSCREEN_HEIGHT, SDL_WINDOW_OPENGL|SDL_WINDOW_SHOWN|SDL_WINDOW_ALLOW_HIGHDPI);
#endif
#else
	sdl_window = SDL_CreateWindow(APPNAME" SDL",
		SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
		FULLSCREEN_WIDTH, FULLSCREEN_HEIGHT,
		SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
#endif
	if (sdl_window == NULL) {
		p6logd("sdl_window: %ld", sdl_window);
	}

#ifdef USE_OGLES11
	SDL_GLContext glcontext = SDL_GL_CreateContext(sdl_window);

        glClearColor( 0, 0, 0, 0 );

	glEnable(GL_TEXTURE_2D);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glEnable(GL_BLEND);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	//glViewport(0, 0, 800, 600); //OpenGL
	glViewport(0, 0, sdl_dispmode.w, sdl_dispmode.h);
	// OpenGL800x600
	// 800x600
	glOrthof(0, 800, 600, 0, -1, 1);
	//  glOrthof(0, 1024, 0, 1024, -1, 1);
	glMatrixMode(GL_MODELVIEW);
#endif

	if (!WinDraw_MenuInit()) {
		WinX68k_Cleanup();
		WinDraw_Cleanup();
		return 1;
	}

	SplashFlag = 20;
	SoundSampleRate = Config.SampleRate;

	StatBar_Show(Config.WindowFDDStat);
	WinDraw_ChangeSize();
	WinDraw_ChangeMode(FALSE);

	WinUI_Init();
	WinDraw_StartupScreen();

	if (!WinX68k_Init()) {
		WinX68k_Cleanup();
		WinDraw_Cleanup();
		return 1;
	}

	if (!WinX68k_LoadROMs()) {
		WinX68k_Cleanup();
		WinDraw_Cleanup();
		exit (1);
	}

	Keyboard_Init(); // WinDraw_Init()

	if (!WinDraw_Init()) {
		WinDraw_Cleanup();
		Error("Error: Can't init screen.\n");
		return 1;
	}

	if ( SoundSampleRate ) {
		ADPCM_Init(SoundSampleRate);
		OPM_Init(4000000/*3579545*/, SoundSampleRate);
#ifndef	NO_MERCURY
		Mcry_Init(SoundSampleRate, winx68k_dir);
#endif
	} else {
		ADPCM_Init(100);
		OPM_Init(4000000/*3579545*/, 100);
#ifndef	NO_MERCURY
		Mcry_Init(100, winx68k_dir);
#endif
	}

	FDD_Init();
	SysPort_Init();
	Mouse_Init();
	Joystick_Init();
	SRAM_Init();
	WinX68k_Reset();

	// Load SCSI ROMs if specified via command line
	if (Config.ScsiExtRomPath[0] != '\0') {
		if (SCSI_LoadExternalROM(Config.ScsiExtRomPath)) {
			printf("Loaded external SCSI ROM: %s\n", Config.ScsiExtRomPath);
		} else {
			printf("Failed to load external SCSI ROM: %s\n", Config.ScsiExtRomPath);
		}
	}
	if (Config.ScsiIntRomPath[0] != '\0') {
		if (SCSI_LoadInternalROM(Config.ScsiIntRomPath)) {
			printf("Loaded internal SCSI ROM: %s\n", Config.ScsiIntRomPath);
		} else {
			printf("Failed to load internal SCSI ROM: %s\n", Config.ScsiIntRomPath);
		}
	}

	// Open host serial device given by --serial (after WinUI_Init -> Serial_Init)
	if (serial_cli_arg != NULL) {
		if (Serial_Open(serial_cli_arg) != 0) {
			fprintf(stderr, "Error: cannot open --serial device: %s\n", serial_cli_arg);
			WinX68k_Cleanup();
			WinDraw_Cleanup();
			return 1;
		}
	}

	Timer_Init();

	MIDI_Init();
	MIDI_SetMimpiMap(Config.ToneMapFile);
	MIDI_EnableMimpiDef(Config.ToneMap);

	if (sdlaudio == 0 && !DSound_Init(Config.SampleRate, Config.BufferSize)) {
		if (Config.DSAlert)
			fprintf(stderr, "Can't init sound.\n");
	}

	ADPCM_SetVolume((BYTE)Config.PCM_VOL);
	OPM_SetVolume((BYTE)Config.OPM_VOL);
#ifndef	NO_MERCURY
	Mcry_SetVolume((BYTE)Config.MCR_VOL);
#endif
	DSound_Play();

	FDD_SetFD(0, Config.FDDImage[0], 0);
	FDD_SetFD(1, Config.FDDImage[1], 0);

	//SDL_StartTextInput();

	while (1) {
		// OPM_RomeoOut(Config.BufferSize * 5);
		if (menu_mode == menu_out
		    && (Config.NoWaitMode || Timer_GetCount())) {
			WinX68k_Exec();
#if defined(ANDROID) || TARGET_OS_IPHONE
			if (vk_cnt > 0) {
				vk_cnt--;
				if (vk_cnt == 0) {
					p6logd("vk_cnt 0");
				}
			}
			if  (menu_cnt > 0) {
				menu_cnt--;
				if (menu_cnt == 0) {
					p6logd("menu_cnt 0");
				}
			}
#endif
			if (SplashFlag) {
				SplashFlag--;
				if (SplashFlag == 0)
					WinDraw_HideSplash();
			}
		}
#ifndef PSP
		menu_key_down = SDLK_UNKNOWN;

		while (SDL_PollEvent(&ev)) {
			switch (ev.type) {
			case SDL_QUIT:
				goto end_loop;
			case SDL_WINDOWEVENT:
				switch (ev.window.event) {
				case SDL_WINDOWEVENT_RESIZED:
				case SDL_WINDOWEVENT_SIZE_CHANGED:
					// Window resized - renderer will adapt automatically
					// thanks to aspect ratio calculation in WinDraw_Draw
					p6logd("Window resized: %dx%d\n", ev.window.data1, ev.window.data2);
					break;
				case SDL_WINDOWEVENT_EXPOSED:
					// Window needs redraw
					Draw_DrawFlag = 1;
					break;
				}
				break;
			case SDL_MOUSEMOTION:
				if (Config.JoyOrMouse && menu_mode == menu_out) {
					Mouse_Event(0, (float)ev.motion.xrel * Config.MouseSpeed / 10.0f,
					               (float)ev.motion.yrel * Config.MouseSpeed / 10.0f);
				}
				break;
			case SDL_MOUSEBUTTONDOWN:
			case SDL_MOUSEBUTTONUP:
				if (Config.JoyOrMouse && menu_mode == menu_out) {
					int button = 0;
					if (ev.button.button == SDL_BUTTON_LEFT)
						button = 1;
					else if (ev.button.button == SDL_BUTTON_RIGHT)
						button = 2;
					if (button) {
						Mouse_Event(button, (ev.type == SDL_MOUSEBUTTONDOWN) ? 1.0f : 0.0f, 0);
					}
				}
				break;
#if defined(ANDROID) || TARGET_OS_IPHONE
			case SDL_APP_WILLENTERBACKGROUND:
				DSound_Stop();
				break;
			case SDL_APP_WILLENTERFOREGROUND:
				DSound_Play();
				break;
			case SDL_FINGERDOWN:
				//p6logd("FINGERDOWN: tid: %lld,,, x:%f y:%f", ev.tfinger.touchId, ev.tfinger.x, ev.tfinger.y);
				if (touchId == -1) {
					touchId = ev.tfinger.touchId;
				}
				break;
			case SDL_FINGERMOTION:
				float kx, ky, dx, dy;
				p6logd("FM: x:%f y:%f dx:%f dy:%f\n", ev.tfinger.x, ev.tfinger.y, ev.tfinger.dx, ev.tfinger.dy);
				if (vk_cnt == 0) {
					kx = ev.tfinger.x * 800;
					ky = ev.tfinger.y * 600;
					dx = ev.tfinger.dx * 800;
					dy = ev.tfinger.dy * 600;
					if (kbd_x < kx && kbd_x + kbd_w > kx &&
					    kbd_y < ky && kbd_y + kbd_h > ky) {
						kbd_x += dx;
						kbd_y += dy;
						if (kbd_x < 0) kbd_x = 0;
						if (kbd_y < 0) kbd_y = 0;
						if (kbd_x > 700) {
							vk_cnt = -1;
						}
						if (kbd_y > 550) kbd_y = 550;
					}
				} else if (Config.JoyOrMouse) { // Mouse mode is off when the keyboard is active
					Mouse_Event(0, ev.tfinger.dx * 50 * Config.MouseSpeed, ev.tfinger.dy * 50 * Config.MouseSpeed);
				}
				break;
#endif
			case SDL_KEYDOWN:
#if defined(ANDROID) || TARGET_OS_IPHONE
				static DWORD bef = 0;
				DWORD now;
				switch (ev.key.keysym.sym) {
				case SDLK_AC_BACK:
					now = timeGetTime();
					if (now - bef < 1000) {
						goto end_loop;
					}
					bef = now;
					break;
				case SDLK_MENU:
					if (menu_mode == menu_out) {
						menu_mode = menu_enter;
						DSound_Stop();
					} else {
						DSound_Play();
						menu_mode = menu_out;
					}
					break;
				}
#endif
				// F11: Toggle fullscreen
				if (ev.key.keysym.sym == SDLK_F11) {
					WinDraw_ToggleFullscreen();
				}
				// F12: Toggle menu
				if (ev.key.keysym.sym == SDLK_F12) {
					if (menu_mode == menu_out) {
						menu_mode = menu_enter;
						DSound_Stop();
					} else {
						DSound_Play();
						menu_mode = menu_out;
					}
				}
#ifdef WIN68DEBUG
				if (ev.key.keysym.sym == SDLK_F10) {
					traceflag ^= 1;
					printf("trace %s\n", (traceflag)?"on":"off");
				}
#endif
				if (menu_mode != menu_out) {
					menu_key_down = ev.key.keysym.sym;
				} else {
					Keyboard_KeyDown(ev.key.keysym.sym);
				}
				break;
			case SDL_KEYUP:
				Keyboard_KeyUp(ev.key.keysym.sym);
				break;
			}
		}
#endif //PSP

#ifdef PSP
		if (Joystick_get_downstate_psp(PSP_CTRL_START)) {
			if (menu_mode == menu_out) { 
				menu_mode = menu_enter;
				DSound_Stop();
			} else {
				DSound_Play();
				menu_mode = menu_out;
			}
		}

		if (menu_mode == menu_out
		    && Joystick_get_downstate_psp(PSP_CTRL_SELECT)) {
			Keyboard_ToggleSkbd();
			// 2
			Joystick_reset_downstate_psp(PSP_CTRL_SELECT);
		}

		if (menu_mode == menu_out && Keyboard_IsSwKeyboard()) {
			Joystick_mv_anapad_psp();
			Joystatic_reset_anapad_psp();
			Keyboard_skbd();
		}
#endif

#if defined(ANDROID) || TARGET_OS_IPHONE

		state = Joystick_get_vbtn_state(7);

		if (menu_mode == menu_in) {
			if (state == VBTN_OFF && menu_cnt == 0) {
				menu_cnt = -2;
			}
			if (state == VBTN_ON && menu_cnt == -2) {
				DSound_Play();
				menu_mode = menu_out;
			}
		} else if (menu_mode == menu_out) {
			if (state == VBTN_OFF && menu_cnt == -2) {
				menu_cnt = -1;
			}
			if (menu_cnt == -1 && state == VBTN_ON) {
				p6logd("menu_cnt start");
				menu_cnt = 20;
			} else if (menu_cnt > 0 && state == VBTN_OFF) {
				menu_cnt = -1;
			}
			if (menu_cnt == 0) {
				p6logd("menu mode on");
				menu_mode = menu_enter;
				DSound_Stop();
			}
		}

#endif
		if (menu_mode != menu_out) {
			int ret; 

#ifdef PSP
			Joystick_Update(TRUE);
#else
			Joystick_Update(TRUE, menu_key_down);
#endif
			ret = WinUI_Menu(menu_mode == menu_enter);
			menu_mode = menu_in;
			if (ret == WUM_MENU_END) {
				DSound_Play();
				menu_mode = menu_out;
			} else if (ret == WUM_EMU_QUIT) {
				goto end_loop;
			}
		}
#ifdef PSP
		if (exit_flag) {
			goto end_loop;
		}
#endif

#if defined(ANDROID) || TARGET_OS_IPHONE

		if (menu_mode == menu_out) {
			state = Joystick_get_vbtn_state(6);
			if (vk_cnt == -1 && state == VBTN_ON) {
				p6logd("vk_cnt start");
				vk_cnt = 20;
			} else if (vk_cnt > 0 && state == VBTN_OFF) {
				vk_cnt = -1;
			}
			if (kbd_x > 700 && vk_cnt == 0) {
				kbd_x = 0, kbd_y = 0;
				p6logd("do_kbd");
			}
			if (kbd_x < 700) {
#ifdef USE_OGLES11
				Keyboard_skbd();
#endif
			}
		}
#endif

	}
end_loop:
	Memory_WriteB(0xe8e00d, 0x31);	// SRAM
	Memory_WriteD(0xed0040, Memory_ReadD(0xed0040)+1); // (min.)
	Memory_WriteD(0xed0044, Memory_ReadD(0xed0044)+1);

	OPM_Cleanup();
#ifndef	NO_MERCURY
	Mcry_Cleanup();
#endif

	Joystick_Cleanup();
	SRAM_Cleanup();
	FDD_Cleanup();
	//CDROM_Cleanup();
	MIDI_Cleanup();
	DSound_Cleanup();
	WinX68k_Cleanup();
	WinDraw_Cleanup();
	WinDraw_CleanupScreen();

	SaveConfig();

#if defined(PSP)
	puts("before end");
	sceKernelExitGame();
#elif defined(ANDROID) || TARGET_OS_IPHONE
	exit(0);
#endif
	return 0;
}

