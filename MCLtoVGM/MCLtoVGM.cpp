#include <vector>
#include <iostream>
#include <fstream>
#include <algorithm>
#include <string>
#include <cmath>

#include "VGM.hpp"

#pragma pack(push)
#pragma pack(1)
struct LEN_TIME {
	unsigned __int8 timeH : 5; // event time
	unsigned __int8 len : 3; // bytes per interrupt
	unsigned __int8 timeL; // event time
};

struct PSG_TP {
	unsigned __int8 H : 4; // TP high
	unsigned __int8 : 2; // not used
	unsigned __int8 key : 2; // must be 0
	unsigned __int8 L; // TP low
};

struct PSG_VOL {
	unsigned __int8 VOL : 4; // Volume
	unsigned __int8 key : 4; // must be 0x8
};

struct Event_Chain {
	unsigned __int8 len;
	unsigned __int16 Next : 14;
	unsigned __int16 key : 2; // must be 1
};

struct MSX_PSG {
	unsigned __int8 sig;
	unsigned __int16 Load_Address_Start;
	unsigned __int16 Load_Address_End; // Fllesize =  Load_Address_End - Load_Address_Start + 1 + 7
	unsigned __int16 unk;
	unsigned __int8 body[];
};

constexpr size_t CHs = 3;

struct NOTE {
	size_t time_abs;
	size_t counter;
	union Tone_Period TP;
	unsigned __int8 volume;
	unsigned __int8 CH;


	bool operator < (const struct NOTE& out) const {
		if (this->time_abs < out.time_abs) {
			return true;
		}
		else if (this->time_abs > out.time_abs) {
			return false;
		}
		else if (this->CH < out.CH) {
			return true;
		}
		else if (this->CH > out.CH) {
			return false;
		}
		else if (this->counter < out.counter) {
			return true;
		}
		else {
			return false;
		}
	}
};

constexpr size_t MSX_VSYNC_NTSC = 60;  // Hz
constexpr double MCL_TICK_MS = 1000.0 / MSX_VSYNC_NTSC;
constexpr uint8_t MAKO_TEMPO = static_cast<uint8_t>(545455.0 / (480.0 * MCL_TICK_MS) + 0.5);

// MSX PSG Frequency Table (Octave 1)
// f_clock = 1,789,772.5 Hz
// TonePeriod = round(f_clock / (16 * Frequency))
const uint16_t psg_freq_table[12] = {
	0x0D5D, 0x0C9C, 0x0BE7, 0x0B3C, 0x0A9B, 0x0A02,
	0x0973, 0x08EB, 0x086B, 0x07F2, 0x0780, 0x0714,
};

void get_note_octave(uint16_t period, int& octave, int& note, int& detune) {
	if (period == 0) {
		octave = 0; note = 0; detune = 0; return;
	}
	octave = 0;
	while (octave < 7 && (psg_freq_table[0] >> (octave + 1)) > period) {
		octave++;
	}

	int best_note = 1;
	int min_diff = 1000000;
	for (int n = 1; n <= 12; n++) {
		int p = psg_freq_table[n - 1] >> octave;
		int diff = abs((int)p - (int)period);
		if (diff < min_diff) {
			min_diff = diff;
			best_note = n;
		}
	}
	note = best_note;
	int blk_fnum = psg_freq_table[note - 1] >> octave;
	detune = ((int)blk_fnum - (int)period) * 4;
	if (detune > 127) detune = 127;
	if (detune < -128) detune = -128;
}

class MakoData {
public:
	std::vector<uint8_t> body;

	MakoData() {
		body.assign(0x34 + sizeof(SSG_emulation), 0);
		body[0] = 0x34; // chiptune_addr = 0x34 (52)
		body[1] = 0x00;
		body[2] = 0x00;
		body[3] = 0x01; // ver = 1
		memcpy(body.data() + 0x34, &SSG_emulation, sizeof(SSG_emulation));
	}

	void write_note(uint8_t note, uint32_t length) {
		if (length == 0) return;
		while (length > 0xffff) {
			body.push_back(note + 13);
			body.push_back(0xff);
			body.push_back(0xff);
			length -= 0xffff;
		}
		if (length > 255) {
			body.push_back(note + 13);
			body.push_back(length & 0xff);
			body.push_back((length >> 8) & 0xff);
		}
		else {
			body.push_back(note);
			body.push_back((uint8_t)length);
		}
	}

	void convert(std::vector<struct NOTE> ch_events[3]) {
		for (int i = 0; i < 3; i++) {
			int mako_ch = i + 3;

			uint16_t part_list_offset = (uint16_t)body.size();
			body.push_back(0); body.push_back(0); // placeholder for block_offset
			body.push_back(0x00); body.push_back(0xff); // loop to block 0

			uint16_t h_off = 4 + mako_ch * 4;
			body[h_off] = part_list_offset & 0xff;
			body[h_off + 1] = (part_list_offset >> 8) & 0xff;

			uint16_t block_data_offset = (uint16_t)body.size();
			body[part_list_offset] = block_data_offset & 0xff;
			body[part_list_offset + 1] = (block_data_offset >> 8) & 0xff;

			// Set Tempo at the start of the first part
			if (i == 0) {
				body.push_back(0xf4);
				body.push_back(MAKO_TEMPO);
			}

			// Force Q8 (Full Gate Time)
			body.push_back(0xf2);
			body.push_back(7);

			int last_note = 0;
			uint8_t last_vol = 0xff;
			int last_octave = -1;
			int last_detune = 0x7fff;
			size_t time_param_changed = 0;

			for (const auto& n : ch_events[i]) {
				int octave, note, detune;
				get_note_octave(n.TP.A, octave, note, detune);

				if (n.volume != last_vol || octave != last_octave || detune != last_detune || note != last_note) {
					size_t duration = n.time_abs - time_param_changed;
					if (duration > 0) {
						write_note((uint8_t)last_note, (uint32_t)duration);
					}
					time_param_changed = n.time_abs;

					if (n.TP.A == 0xFFFF) break;

					// Update Volume
					if (n.volume != last_vol) {
						body.push_back(0xf9);
						body.push_back(n.volume << 3);
						last_vol = n.volume;
					}

					// Update TP -> Octave, Note, Detune
					if (octave != last_octave) {
						body.push_back(0xf0);
						body.push_back((uint8_t)octave);
						last_octave = octave;
					}
					if (detune != last_detune) {
						body.push_back(0xfc);
						body.push_back((uint8_t)detune);
						last_detune = detune;
					}
					last_note = note;
				}
			}
			body.push_back(0xff); // Next Block
		}
	}

	size_t out(const wchar_t* filename) {
		std::wstring outname(filename);
		size_t pos = outname.find_last_of(L'.');
		if (pos != std::wstring::npos) {
			outname = outname.substr(0, pos);
		}
		outname += L".m";
		std::ofstream outfile(outname, std::ios::binary);
		if (!outfile) return 0;
		outfile.write((const char*)body.data(), body.size());
		outfile.close();
		return body.size();
	}
};

#pragma pack(pop)

int wmain(int argc, wchar_t** argv)
{
	bool debug = false;
	if (argc < 2) {
		std::wcerr << L"Usage: " << *argv << L" file ..." << std::endl;
		exit(-1);
	}

	while (--argc) {
		std::ifstream infile(*++argv, std::ios::binary);

		if (!infile) {
			std::wcerr << L"File " << *argv << L" open error." << std::endl;

			continue;
		}

		std::vector<__int8> inbuf{ std::istreambuf_iterator<__int8>(infile), std::istreambuf_iterator<__int8>() };

		infile.close();

		struct MSX_PSG* in = (MSX_PSG*)&inbuf.at(0);

		if (in->sig != 0xFE) {
			std::wcerr << L"Wrong format" << *argv << L". ignore." << std::endl;

			continue;
		}
		std::wcout << L"File " << *argv << L" size " << in->Load_Address_End - in->Load_Address_Start + 1 + 7 << L" bytes." << std::endl;

		std::vector<struct NOTE> ChEvents[CHs];
		struct Event_Chain* Ch[CHs];
		Ch[0] = (struct Event_Chain*)in->body;
		Ch[1] = (struct Event_Chain*)((__int8*)(Ch[0] + 1) + Ch[0]->len);
		Ch[2] = (struct Event_Chain*)((__int8*)(Ch[1] + 1) + Ch[1]->len);

		bool in_events = true;
		size_t time_total = 0;
		size_t Counter = 0;
		while (in_events) {
			size_t time_total_Ch[3];
			for (size_t i = 0; i < CHs; i++) {
				time_total_Ch[i] = time_total;

				size_t Chlen = Ch[i]->len - 2;
				struct LEN_TIME* lw = (struct LEN_TIME*)((unsigned __int8*)(Ch[i] + 1) + 1);

				while (Chlen) {
					size_t time = ((size_t)lw->timeH << 8) + (size_t)lw->timeL;
					size_t len_tmp = lw->len;
					struct NOTE n;
					n.counter = Counter++;
					n.CH = i;
					n.TP.A = 0;
					n.volume = 0;
					n.time_abs = time_total_Ch[i];
					time_total_Ch[i] += time;

					__int8* event = (__int8*)(lw + 1);
					while (len_tmp) {
						struct PSG_VOL* pVOL;
						struct PSG_TP* pTP;
						switch (*event & 0xF0) {
						case 0x80:
							pVOL = (struct PSG_VOL*)event;
							n.volume = pVOL->VOL;

							event++;
							len_tmp--;
							break;
						case 0x00:
							pTP = (struct PSG_TP*)event;
							n.TP.B.H = pTP->H;
							n.TP.B.L = pTP->L;

							event += 2;
							len_tmp -= 2;
							break;
						default:
							std::wcout << L"not yet implement." << std::endl;
						}
					}
					ChEvents[i].push_back(n);

					Chlen -= sizeof(struct LEN_TIME);
					Chlen -= lw->len;
					lw = (struct LEN_TIME*)((unsigned __int8*)(lw + 1) + lw->len);
				}

				struct NOTE n;
				n.counter = Counter++;
				n.CH = i;
				n.TP.A = 0;
				n.volume = 0;
				n.time_abs = time_total_Ch[i];
				ChEvents[i].push_back(n);

			}
			if (!Ch[0]->key && !Ch[1]->key && !Ch[2]->key) {
				in_events = false;
			}

			for (size_t i = 0; i < CHs; i++) {
				if (time_total_Ch[i] > time_total) {
					time_total = time_total_Ch[i];
				}
				Ch[i] = (struct Event_Chain*)&inbuf.at(Ch[i]->Next);
			}
		}

		for (int i = 0; i < CHs; i++) {
			struct NOTE n;
			n.counter = Counter++;
			n.CH = i;
			n.TP.A = 0xFFFF;
			n.volume = 0;
			n.time_abs = time_total;
			ChEvents[i].push_back(n);
			std::sort(ChEvents[i].begin(), ChEvents[i].end());
		}

		MakoData v;
		v.convert(ChEvents);

		inbuf.clear();

		size_t outsize = v.out(*argv);
		if (outsize == 0) {
			std::wcerr << L"File output failed." << std::endl;

			continue;
		}
		else {
			std::wcout << outsize << L" bytes written." << std::endl;
		}

	}

	return 0;
}