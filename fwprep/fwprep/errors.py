"""Exception types for fwprep. Every failure mode named in the project policy
has its own class so callers can react (and tests can assert) precisely."""


class FwprepError(Exception):
    """Base class for all fwprep errors."""


class FirmwareLookupError(FwprepError):
    """The firmware metadata service could not be reached at all."""


class FirmwareNotFoundError(FwprepError):
    """The requested device/version/build combination does not exist."""


class FirmwareMismatchError(FwprepError):
    """Something other than the requested firmware was offered or found.

    fwprep never silently substitutes another build/device/version.
    """


class ChecksumError(FwprepError):
    """Downloaded data failed checksum verification against trusted metadata."""


class KeyLengthError(FwprepError):
    """The supplied key is not a valid AES key length (128/192/256 bits)."""


class InvalidKeyError(FwprepError):
    """The supplied key/IV is not valid hex or otherwise malformed."""


class DecryptionValidationError(FwprepError):
    """Decryption completed mathematically but the plaintext failed validation
    (wrong key, wrong format, truncated input...). No output is kept."""


class DmgFormatError(FwprepError):
    """The file is not a UDIF disk image or is structurally broken."""


class UnsupportedCompressionError(FwprepError):
    """The UDIF uses a block compression this tool cannot decode (LZFSE,
    LZMA, ADC...). Reported loudly, never silently skipped."""
