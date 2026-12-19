-- ~/.config/nvim/lua/plugins/avante.lua
return {
    "yetone/avante.nvim",
    event = "VeryLazy",
    build = "make BUILD_FROM_SOURCE=false", 
    keys = {
        { "<M-l>", "<cmd>AvanteToggle<CR>", mode = { "n", "v" } },
        { "<M-c>", "<cmd>AvanteClear<CR>", mode = { "n", "v" } },
        { "<M-n>", "<cmd>AvanteChatNew<CR>", mode = { "n", "v" } },
    },
    opts = {
        provider = "openai",
        providers = {
            openai = {
                endpoint = "https://openrouter.ai/api/v1",
                model = "openrouter/free",
                api_key_name = "OPENROUTER_API_KEY",
            },
        },
        behaviour = {
            auto_add_current_file = false,
        },
        windows = {
            width = math.floor(vim.o.columns * 0.3),
            ask = {
                start_insert = false,
            },
        },
    },
    dependencies = {
        "nvim-tree/nvim-web-devicons",
        "stevearc/dressing.nvim",
        "nvim-lua/plenary.nvim",
        "MunifTanjim/nui.nvim",
        {
            "ColinKennedy/mega.cmdparse",
            dependencies = { "ColinKennedy/mega.logging" }
        },
        {
            "MeanderingProgrammer/render-markdown.nvim",
            opts = { file_types = { "markdown", "Avante" } },
            ft = { "markdown", "Avante" },
        },
    },
}
