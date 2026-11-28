from .base import Provider, ProviderError


class DisabledProvider(Provider):
    name = "disabled"
    configured = False

    def capabilities(self) -> dict:
        return {"configured": False, "search": False, "import": False}

    def get_book(self, provider_ref: str):
        raise ProviderError("PROVIDER_UNCONFIGURED", "No content provider is configured")

    def get_chapter(self, provider_ref: str, chapter_id: str):
        raise ProviderError("PROVIDER_UNCONFIGURED", "No content provider is configured")
