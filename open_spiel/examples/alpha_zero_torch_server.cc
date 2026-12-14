
#include <algorithm>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "open_spiel/algorithms/alpha_zero_torch/model.h"
#include "open_spiel/algorithms/alpha_zero_torch/vpevaluator.h"
#include "open_spiel/algorithms/mcts.h"
#include "open_spiel/spiel.h"

ABSL_FLAG(std::string, game, "crazyhouse(chess960=true)", "Game");
ABSL_FLAG(std::string, az_path, "", "AlphaZero model directory");
ABSL_FLAG(std::string, az_graph_def, "vpnet.pb", "Model definition");
ABSL_FLAG(int, az_checkpoint, -1, "Checkpoint");
ABSL_FLAG(int, max_simulations, 100, "MCTS simulations");
ABSL_FLAG(double, uct_c, 2.0, "PUCT exploration constant");
ABSL_FLAG(bool, solve, true, "Whether to use MCTS-Solver.");

namespace az = open_spiel::algorithms::torch_az;

class MixedEvaluator : public open_spiel::algorithms::Evaluator {
 public:
  MixedEvaluator(
      std::shared_ptr<open_spiel::algorithms::Evaluator> base,
      double epsilon)
      : base_(std::move(base)), epsilon_(epsilon) {}

  std::vector<double> Evaluate(
      const open_spiel::State& state) override {
    return base_->Evaluate(state);
  }

  open_spiel::ActionsAndProbs Prior(
      const open_spiel::State& state) override {
    auto policy = base_->Prior(state);

    if (policy.empty()) return policy;

    const double uniform = epsilon_ / policy.size();

    for (auto& [action, probability] : policy) {
      probability =
          (1.0 - epsilon_) * probability + uniform;
    }

    return policy;
  }

 private:
  std::shared_ptr<open_spiel::algorithms::Evaluator> base_;
  double epsilon_;
};


std::unique_ptr<open_spiel::State> MakeState(
    const open_spiel::Game& game, const std::string& request) {
  const size_t separator = request.find('|');

  // Backward compatibility: a plain board string.
  if (separator == std::string::npos) {
    return request.empty() ? game.NewInitialState()
                           : game.NewInitialState(request);
  }

  const std::string initial = request.substr(0, separator);
  const std::string actions = request.substr(separator + 1);

  auto state = initial.empty() ? game.NewInitialState()
                               : game.NewInitialState(initial);

  std::istringstream stream(actions);
  std::string token;

  while (std::getline(stream, token, ',')) {
    if (token.empty()) continue;

    size_t consumed = 0;
    int action = std::stoi(token, &consumed);
    if (consumed != token.size()) {
      throw std::invalid_argument("Invalid action: " + token);
    }

    const auto legal = state->LegalActions();
    if (std::find(legal.begin(), legal.end(), action) ==
        legal.end()) {
      throw std::invalid_argument("Illegal replay action: " + token);
    }

    state->ApplyAction(action);
  }

  return state;
}


int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
	bool show_child_visits = false;

  auto game = open_spiel::LoadGame(absl::GetFlag(FLAGS_game));

  az::DeviceManager device_manager;
  device_manager.AddDevice(az::VPNetModel(
      *game, absl::GetFlag(FLAGS_az_path),
      absl::GetFlag(FLAGS_az_graph_def), "/cpu:0"));

  device_manager.Get(0, 0)->LoadCheckpoint(
      absl::GetFlag(FLAGS_az_checkpoint));

  auto evaluator = std::make_shared<az::VPNetEvaluator>(
      &device_manager,
      /*batch_size=*/1,
      /*threads=*/1,
      /*cache_size=*/16384,
      /*cache_shards=*/1);

	auto mixed_evaluator =
    std::make_shared<MixedEvaluator>(evaluator, 0.1);

  open_spiel::algorithms::MCTSBot bot(
      *game, mixed_evaluator,
      absl::GetFlag(FLAGS_uct_c),
      absl::GetFlag(FLAGS_max_simulations),
      /*max_memory_mb=*/1024,
      /*solve=*/absl::GetFlag(FLAGS_solve),
      /*seed=*/0,
      /*verbose=*/false,
      open_spiel::algorithms::ChildSelectionPolicy::PUCT,
      /*dirichlet_alpha=*/0,
      /*dirichlet_epsilon=*/0,
      /*dont_return_chance_node=*/true);

  std::string request;

  while (std::getline(std::cin, request)) {
			std::unique_ptr<open_spiel::State> state;

			try {
				state = MakeState(*game, request);
			} catch (const std::exception& e) {
				std::cerr << "Invalid position request: "
									<< e.what() << std::endl;
				std::cout << "{\"error\":\"invalid position request\"}"
									<< std::endl;
				continue;
			}


			if (state->IsTerminal() || state->IsChanceNode()) {
					std::cout << "{\"error\":\"invalid position\"}"
										<< std::endl;
					continue;
			}

			auto raw = evaluator->Evaluate(*state);
			auto root = bot.MCTSearch(*state);
			int visited_children = 0;
				int total_child_visits = 0;
				int max_child_visits = 0;

				for (const auto& child : root->children) {
					if (child.explore_count > 0) {
						++visited_children;
					}
					total_child_visits += child.explore_count;
					max_child_visits =
							std::max(max_child_visits, child.explore_count);
				}

			const auto& best = root->BestChild();

			// Return the evaluations and selected action.
      double search_value = !root->outcome.empty() ? 
				root->outcome[state->CurrentPlayer()]
						: best.explore_count
								? best.total_reward / best.explore_count
								: 0.0;

		std::vector<const open_spiel::algorithms::SearchNode*> children;

    if (show_child_visits) {
			for (const auto& child : root->children) {
				children.push_back(&child);
			}

			std::sort(children.begin(), children.end(),
								[](const auto* a, const auto* b) {
									return a->explore_count > b->explore_count;
								});
    }



    std::cout
        << "{\"action\":" << best.action
        << ",\"raw_value\":" << raw[state->CurrentPlayer()]
        << ",\"search_value\":" << search_value
        << ",\"visited_children\":" << visited_children
        << ",\"visits\":" << best.explore_count;

    if (show_child_visits) {
      std::cout << ",\"children\":[";

      bool first = true;

      for (const auto* child : children) {
        if (!first) std::cout << ",";
        first = false;

        double q = child->explore_count
            ? child->total_reward / child->explore_count
            : 0.0;

        std::cout
            << "{\"action\":" << child->action
            << ",\"prior\":" << child->prior
            << ",\"visits\":" << child->explore_count
            << ",\"q\":" << q
            << ",\"outcome\":[";

        for (size_t i = 0; i < child->outcome.size(); ++i) {
          if (i > 0) std::cout << ",";
          std::cout << child->outcome[i];
        }

        std::cout << "]}";
      }

      std::cout << "]";
    }

    std::cout << "}" << std::endl;
  }
}

void MixUniform(open_spiel::ActionsAndProbs& policy,
                double epsilon) {
  const double uniform = 1.0 / policy.size();

  for (auto& [action, probability] : policy) {
    probability = (1.0 - epsilon) * probability
                  + epsilon * uniform;
  }
}
