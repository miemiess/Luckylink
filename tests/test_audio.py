import numpy as np
import pytest
import soundfile as sf

from app.audio import convert, import_wav


@pytest.mark.parametrize("subtype", ["PCM_U8", "PCM_16", "PCM_24", "PCM_32", "FLOAT"])
def test_import_stereo(tmp_path, subtype):
    path = tmp_path / "立体声.wav"
    sf.write(path, np.tile([.75, -.25], (44100, 1)), 44100, subtype=subtype)
    samples = np.frombuffer(import_wav(path), "<i2")
    assert len(samples) == 16000
    assert np.all(samples == 8192)


def test_boundaries_and_clipping():
    for n in [4799, 480001]:
        with pytest.raises(ValueError):
            convert(np.zeros(n), 16000)
    vals = np.frombuffer(convert(np.tile([-2., 2.], 2400), 16000), "<i2")
    assert (min(vals), max(vals)) == (-32768, 32767)
    assert len(convert(np.zeros(480000), 16000)) == 960000
