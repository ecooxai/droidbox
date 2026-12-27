"""Writes the camcorder profiles: one file for each largest video size. droidbox-camera chooses the one
that fits the host's camera; Android looks for media_profiles_V1_0.xml if there is none."""
import os
import sys

SIZES = [("cif", 352, 288, 1_000_000), ("480p", 640, 480, 2_500_000),
         ("720p", 1280, 720, 6_000_000), ("1080p", 1920, 1080, 12_000_000)]
VIDEO = ["h264", "hevc", "h263", "m4v"]
AUDIO = [("aac", 8000, 320000, 8000, 48000, 2), ("amrwb", 6600, 23050, 16000, 16000, 1),
         ("amrnb", 5525, 12200, 8000, 8000, 1)]


def profiles(largest):
    out = ['<?xml version="1.0" encoding="utf-8"?>', "<MediaSettings>"]
    for camera in (0, 1):
        out.append(f'<CamcorderProfiles cameraId="{camera}">')
        for name, w, h, rate in SIZES[:largest + 1]:
            out += [f'<EncoderProfile quality="{name}" fileFormat="mp4" duration="60">',
                    f'<Video codec="h264" bitRate="{rate}" width="{w}" height="{h}" frameRate="30"/>',
                    '<Audio codec="aac" bitRate="128000" sampleRate="48000" channels="2"/>',
                    "</EncoderProfile>"]
        out += [f'<ImageEncoding quality="{q}"/>' for q in (95, 80, 70)]
        out += ['<ImageDecoding memCap="20000000"/>', "</CamcorderProfiles>"]
    out += ['<EncoderOutputFileFormat name="3gp"/>', '<EncoderOutputFileFormat name="mp4"/>']
    for codec in VIDEO:
        w, h = (352, 288) if codec in ("h263", "m4v") else (1920, 1088)
        out.append(f'<VideoEncoderCap name="{codec}" enabled="true" minBitRate="64000" maxBitRate="20000000" '
                   f'minFrameWidth="176" maxFrameWidth="{w}" minFrameHeight="144" maxFrameHeight="{h}" '
                   'minFrameRate="1" maxFrameRate="30"/>')
    for codec, low, high, slow, fast, channels in AUDIO:
        out.append(f'<AudioEncoderCap name="{codec}" enabled="true" minBitRate="{low}" maxBitRate="{high}" '
                   f'minSampleRate="{slow}" maxSampleRate="{fast}" minChannels="1" maxChannels="{channels}"/>')
    out += ['<VideoDecoderCap name="wmv" enabled="false"/>', '<AudioDecoderCap name="wma" enabled="false"/>',
            "</MediaSettings>", ""]
    return "\n".join(out)


for i, name in ((1, "480p"), (2, "720p"), (3, "1080p"), (3, "V1_0")):
    with open(os.path.join(sys.argv[1], f"media_profiles_{name}.xml"), "w") as f:
        f.write(profiles(i))
