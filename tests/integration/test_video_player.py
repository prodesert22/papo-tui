"""Play videos recorded with a display rotation through the real libmpv player module."""

from pathlib import Path
import subprocess
import sys
import tempfile

PLAYER_TEST, MODULE, FFMPEG = sys.argv[1:4]

with tempfile.TemporaryDirectory(prefix="papo-video-player-") as directory:
    root = Path(directory)

    def ffmpeg(*args):
        subprocess.run(
            [FFMPEG, "-v", "error", *map(str, args), "-threads", "1", "-y"],
            check=True,
            capture_output=True,
        )

    def row(left, right):
        return (bytes(left) * 32 + bytes(right) * 32) * 16

    # Red, green, blue and white quadrants of a 64x32 picture, as the sensor stored it.
    quadrants = root / "quadrants.ppm"
    quadrants.write_bytes(
        b"P6\n64 32\n255\n" + row((255, 0, 0), (0, 255, 0)) + row((0, 0, 255), (255, 255, 255))
    )
    upright = root / "0.mp4"
    ffmpeg(
        "-loop", "1", "-framerate", "10", "-i", quadrants, "-t", "1.5",
        "-c:v", "mpeg4", "-pix_fmt", "yuv420p", "-an", upright,
    )  # fmt: skip
    cases = [upright]
    for degrees in (90, 180, 270):
        # The pixels stay as stored; only the display matrix of the stream changes.
        clip = root / f"{degrees}.mp4"
        ffmpeg("-display_rotation", degrees, "-i", upright, "-c", "copy", clip)
        cases.append(clip)
    arguments = []
    for clip in cases:
        # ffmpeg turns the first frame by the display matrix, as a phone shows the video.
        reference = clip.with_suffix(".ppm")
        ffmpeg("-i", clip, "-frames:v", "1", reference)
        arguments += [str(clip), str(reference)]
    subprocess.run([PLAYER_TEST, MODULE, *arguments], check=True)
