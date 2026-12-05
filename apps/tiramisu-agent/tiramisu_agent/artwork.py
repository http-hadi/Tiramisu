"""The user-supplied artwork is the coordinate space for the reference interface."""
from functools import lru_cache
from importlib.resources import files

from PIL import Image

SCREENS = ("connect", "provider", "console")


@lru_cache(maxsize=len(SCREENS))
def reference_image(screen):
    if screen not in SCREENS:
        raise ValueError(f"Unknown reference screen: {screen}")
    with files(__package__).joinpath("reference", f"{screen}.jpg").open("rb") as resource:
        with Image.open(resource) as image:
            return image.convert("RGB")


def reference_path(screen):
    return files(__package__).joinpath("reference", f"{screen}.jpg")
